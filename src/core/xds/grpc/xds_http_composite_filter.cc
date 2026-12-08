//
// Copyright 2025 gRPC authors.
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.
//

#include "src/core/xds/grpc/xds_http_composite_filter.h"

#include "envoy/config/core/v3/extension.upb.h"
#include "envoy/extensions/common/matching/v3/extension_matcher.upb.h"
#include "envoy/extensions/common/matching/v3/extension_matcher.upbdefs.h"
#include "envoy/extensions/filters/common/matcher/action/v3/skip_action.upb.h"
#include "envoy/extensions/filters/common/matcher/action/v3/skip_action.upbdefs.h"
#include "envoy/extensions/filters/http/composite/v3/composite.upb.h"
#include "envoy/extensions/filters/http/composite/v3/composite.upbdefs.h"
#include "src/core/filter/composite/composite_filter.h"
#include "src/core/util/validation_errors.h"
#include "src/core/xds/grpc/xds_bootstrap_grpc.h"
#include "src/core/xds/grpc/xds_common_types_parser.h"
#include "src/core/xds/grpc/xds_http_filter.h"
#include "src/core/xds/grpc/xds_http_filter_registry.h"
#include "src/core/xds/grpc/xds_matcher.h"
#include "src/core/xds/grpc/xds_matcher_action.h"
#include "src/core/xds/grpc/xds_matcher_context.h"
#include "src/core/xds/grpc/xds_matcher_parse.h"
#include "src/core/xds/xds_client/xds_client.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"

namespace grpc_core {

absl::string_view XdsHttpCompositeFilterFactory::ConfigProtoName() const {
  return "envoy.extensions.common.matching.v3.ExtensionWithMatcher";
}

absl::string_view XdsHttpCompositeFilterFactory::OverrideConfigProtoName()
    const {
  return "envoy.extensions.common.matching.v3.ExtensionWithMatcherPerRoute";
}

void XdsHttpCompositeFilterFactory::PopulateSymtab(upb_DefPool* symtab) const {
  envoy_extensions_common_matching_v3_ExtensionWithMatcher_getmsgdef(symtab);
  envoy_extensions_common_matching_v3_ExtensionWithMatcherPerRoute_getmsgdef(
      symtab);
  envoy_extensions_filters_common_matcher_action_v3_SkipFilter_getmsgdef(
      symtab);
  envoy_extensions_filters_http_composite_v3_Composite_getmsgdef(symtab);
  envoy_extensions_filters_http_composite_v3_ExecuteFilterAction_getmsgdef(
      symtab);
}

void XdsHttpCompositeFilterFactory::AddFilter(
    FilterChainBuilder& builder,
    RefCountedPtr<const FilterConfig> config) const {
  builder.AddFilter<CompositeFilter>(std::move(config));
}

namespace {

// Maximum nesting depth of composite filters. Each nesting level adds stack
// frames when the filter chain is parsed (ParseTopLevelConfig() re-enters
// through ParseFilter() for a nested composite filter), so unbounded
// nesting lets a control plane crash the process with a stack overflow
// during parsing. The matcher-tree parser already caps its own recursion
// at 16, but it restarts its depth count for each nested composite filter,
// so the depth must be tracked here. The same bound is used for
// consistency with that cap; realistic configurations nest at most one or
// two levels deep.
constexpr int kMaxCompositeFilterNestingDepth = 16;

// Current nesting depth of composite filter parsing on this thread.
// ParseTopLevelConfig() and ParseOverrideConfig() both funnel through
// ParseMatcher(), so this tracks the depth across the recursive re-entries
// via ParseFilter(). Decoding of a single resource happens on one thread
// and the depth is restored to zero when the outermost parse returns, so
// concurrent decodes on other threads are unaffected.
thread_local int g_composite_filter_nesting_depth = 0;

// Matcher action factory for SkipFilter.
class SkipFilterActionFactory final : public XdsMatcherActionFactory {
 public:
  absl::string_view type() const override {
    return CompositeFilter::SkipFilterAction::Type().name();
  }

  std::unique_ptr<XdsMatcher::Action> ParseAndCreateAction(
      const XdsResourceType::DecodeContext& context,
      absl::string_view serialized_value,
      ValidationErrors* errors) const override {
    const auto* skip_filter =
        envoy_extensions_filters_common_matcher_action_v3_SkipFilter_parse(
            serialized_value.data(), serialized_value.size(), context.arena);
    if (skip_filter == nullptr) {
      errors->AddError("could not parse SkipFilter action");
      return nullptr;
    }
    return std::make_unique<CompositeFilter::SkipFilterAction>();
  }
};

// Matcher action factory for ExecuteFilterAction.
class ExecuteFilterActionFactory final : public XdsMatcherActionFactory {
 public:
  absl::string_view type() const override {
    return CompositeFilter::ExecuteFilterAction::Type().name();
  }

  std::unique_ptr<XdsMatcher::Action> ParseAndCreateAction(
      const XdsResourceType::DecodeContext& context,
      absl::string_view serialized_value,
      ValidationErrors* errors) const override {
    const auto* execute_filter =
        envoy_extensions_filters_http_composite_v3_ExecuteFilterAction_parse(
            serialized_value.data(), serialized_value.size(), context.arena);
    if (execute_filter == nullptr) {
      errors->AddError("could not parse ExecuteFilterAction");
      return nullptr;
    }
    const auto& http_filter_registry =
        DownCast<const GrpcXdsBootstrap&>(context.client->bootstrap())
            .http_filter_registry();
    std::vector<CompositeFilter::ExecuteFilterAction::Filter> filters;
    if (const auto* filter_chain =
            envoy_extensions_filters_http_composite_v3_ExecuteFilterAction_filter_chain(
                execute_filter);
        filter_chain != nullptr) {
      size_t num_filters;
      const auto* const* typed_configs =
          envoy_extensions_filters_http_composite_v3_FilterChainConfiguration_typed_config(
              filter_chain, &num_filters);
      // A single filter_chain is a subset of the Listener's total filter
      // count, so it can never legitimately exceed kMaxHttpFilters.
      // Reject it here, during parsing, instead of letting an unbounded
      // nested chain be parsed in full before the total count is checked.
      if (num_filters > kMaxHttpFilters) {
        errors->AddError(absl::StrCat(
            "too many filters in composite filter_chain: ", num_filters,
            " (max ", kMaxHttpFilters, ")"));
      }
      for (size_t i = 0; i < num_filters; ++i) {
        const auto* typed_config = typed_configs[i];
        filters.push_back(
            ParseFilter(context, http_filter_registry, typed_config, errors));
      }
    } else if (
        const auto* typed_config =
            envoy_extensions_filters_http_composite_v3_ExecuteFilterAction_typed_config(
                execute_filter);
        typed_config != nullptr) {
      filters.push_back(
          ParseFilter(context, http_filter_registry, typed_config, errors));
    } else {
      errors->AddError("one of typed_config or filter_chain must be set");
    }
    uint32_t sample_per_million = 1000000;
    const auto* sample_percent_proto =
        envoy_extensions_filters_http_composite_v3_ExecuteFilterAction_sample_percent(
            execute_filter);
    if (sample_percent_proto != nullptr) {
      const auto* default_value =
          envoy_config_core_v3_RuntimeFractionalPercent_default_value(
              sample_percent_proto);
      if (default_value == nullptr) {
        ValidationErrors::ScopedField field(errors,
                                            ".sample_percent.default_value");
        errors->AddError("field not set");
      } else {
        sample_per_million = ParseFractionalPercent(default_value);
      }
    }
    return std::make_unique<CompositeFilter::ExecuteFilterAction>(
        std::move(filters), sample_per_million);
  }

 private:
  static CompositeFilter::ExecuteFilterAction::Filter ParseFilter(
      const XdsResourceType::DecodeContext& context,
      const XdsHttpFilterRegistry& http_filter_registry,
      const envoy_config_core_v3_TypedExtensionConfig* typed_config,
      ValidationErrors* errors) {
    absl::string_view name = UpbStringToAbsl(
        envoy_config_core_v3_TypedExtensionConfig_name(typed_config));
    const auto* any =
        envoy_config_core_v3_TypedExtensionConfig_typed_config(typed_config);
    ValidationErrors::ScopedField field(errors, ".typed_config.typed_config");
    auto extension = ExtractXdsExtension(context, any, errors);
    const XdsHttpFilterFactory* factory = nullptr;
    RefCountedPtr<const FilterConfig> config;
    if (extension.has_value()) {
      factory = http_filter_registry.GetFilterForTopLevelType(extension->type);
      if (factory == nullptr) {
        errors->AddError("unsupported filter type");
      } else if (factory->IsTerminalFilter()) {
        errors->AddError(
            "terminal filters may not be used under composite filter");
      } else {
        config =
            factory->ParseTopLevelConfig(name, context, *extension, errors);
      }
    }
    return {factory, std::move(config)};
  }
};

std::unique_ptr<XdsMatcher> ParseMatcher(
    const XdsResourceType::DecodeContext& context,
    const xds_type_matcher_v3_Matcher* matcher, ValidationErrors* errors) {
  if (g_composite_filter_nesting_depth >= kMaxCompositeFilterNestingDepth) {
    errors->AddError(absl::StrCat(
        "composite filter nesting exceeds max depth of ",
        kMaxCompositeFilterNestingDepth));
    return nullptr;
  }
  ++g_composite_filter_nesting_depth;
  XdsMatcherActionRegistry action_registry;
  action_registry.AddActionFactory(std::make_unique<SkipFilterActionFactory>());
  action_registry.AddActionFactory(
      std::make_unique<ExecuteFilterActionFactory>());
  auto parsed_matcher = ParseXdsMatcher(context, matcher, action_registry,
                                        RpcMatchContext::Type(),
                                        /*allow_keep_matching=*/false, errors);
  --g_composite_filter_nesting_depth;
  return parsed_matcher;
}

}  // namespace

RefCountedPtr<const FilterConfig>
XdsHttpCompositeFilterFactory::ParseTopLevelConfig(
    absl::string_view /*instance_name*/,
    const XdsResourceType::DecodeContext& context,
    const XdsExtension& extension, ValidationErrors* errors) const {
  const absl::string_view* serialized_filter_config =
      std::get_if<absl::string_view>(&extension.value);
  if (serialized_filter_config == nullptr) {
    errors->AddError("could not parse composite filter config");
    return nullptr;
  }
  auto* extension_with_matcher =
      envoy_extensions_common_matching_v3_ExtensionWithMatcher_parse(
          serialized_filter_config->data(), serialized_filter_config->size(),
          context.arena);
  if (extension_with_matcher == nullptr) {
    errors->AddError("could not parse composite filter config");
    return nullptr;
  }
  // Check extension_config.
  const auto* extension_config =
      envoy_extensions_common_matching_v3_ExtensionWithMatcher_extension_config(
          extension_with_matcher);
  if (extension_config == nullptr) {
    ValidationErrors::ScopedField field(errors, ".extension_config");
    errors->AddError("field not set");
  } else {
    ValidationErrors::ScopedField field(errors,
                                        ".extension_config.typed_config");
    const auto* typed_config =
        envoy_config_core_v3_TypedExtensionConfig_typed_config(
            extension_config);
    auto extension = ExtractXdsExtension(context, typed_config, errors);
    if (extension.has_value()) {
      if (extension->type !=
          "envoy.extensions.filters.http.composite.v3.Composite") {
        errors->AddError("unsupported extension config type");
      }
    }
  }
  // Parse matcher.
  auto config = MakeRefCounted<CompositeFilter::Config>();
  const auto* matcher =
      envoy_extensions_common_matching_v3_ExtensionWithMatcher_xds_matcher(
          extension_with_matcher);
  if (matcher != nullptr) {
    ValidationErrors::ScopedField field(errors, ".xds_matcher");
    config->matcher = ParseMatcher(context, matcher, errors);
  }
  return config;
}

RefCountedPtr<const FilterConfig>
XdsHttpCompositeFilterFactory::ParseOverrideConfig(
    absl::string_view /*instance_name*/,
    const XdsResourceType::DecodeContext& context,
    const XdsExtension& extension, ValidationErrors* errors) const {
  const absl::string_view* serialized_filter_config =
      std::get_if<absl::string_view>(&extension.value);
  if (serialized_filter_config == nullptr) {
    errors->AddError("could not parse composite filter override config");
    return nullptr;
  }
  auto* extension_with_matcher =
      envoy_extensions_common_matching_v3_ExtensionWithMatcherPerRoute_parse(
          serialized_filter_config->data(), serialized_filter_config->size(),
          context.arena);
  if (extension_with_matcher == nullptr) {
    errors->AddError("could not parse composite filter override config");
    return nullptr;
  }
  ValidationErrors::ScopedField field(errors, ".xds_matcher");
  auto config = MakeRefCounted<CompositeFilter::Config>();
  config->matcher = ParseMatcher(
      context,
      envoy_extensions_common_matching_v3_ExtensionWithMatcherPerRoute_xds_matcher(
          extension_with_matcher),
      errors);
  return config;
}

size_t XdsHttpCompositeFilterFactory::CountFilters(
    const FilterConfig& config) const {
  const auto& composite_config =
      DownCast<const CompositeFilter::Config&>(config);
  // The composite filter itself.
  size_t count = 1;
  if (composite_config.matcher == nullptr) return count;
  composite_config.matcher->ForEachAction(
      [&](const XdsMatcher::Action& action) {
        if (action.type() != CompositeFilter::ExecuteFilterAction::Type()) {
          return;
        }
        const auto& execute_filter_action =
            DownCast<const CompositeFilter::ExecuteFilterAction&>(action);
        for (const auto& filter : execute_filter_action.filter_chain()) {
          if (filter.factory != nullptr &&
              filter.filter_config != nullptr) {
            // Counts the nested filter itself plus any filters nested
            // inside it, recursing into nested composite filters.
            count += filter.factory->CountFilters(*filter.filter_config);
          } else {
            // Filter failed to parse; count the entry itself.
            ++count;
          }
        }
      });
  return count;
}

RefCountedPtr<const FilterConfig> XdsHttpCompositeFilterFactory::MergeConfigs(
    RefCountedPtr<const FilterConfig> top_level_config,
    RefCountedPtr<const FilterConfig> virtual_host_override_config,
    RefCountedPtr<const FilterConfig> route_override_config,
    RefCountedPtr<const FilterConfig> cluster_weight_override_config,
    XdsTransportFactory& transport_factory, Blackboard& blackboard) const {
  // Get the config to use via our base class.
  auto config_to_use = XdsHttpFilterFactory::MergeConfigs(
      std::move(top_level_config), std::move(virtual_host_override_config),
      std::move(route_override_config),
      std::move(cluster_weight_override_config), transport_factory, blackboard);
  auto& composite_config =
      DownCast<const CompositeFilter::Config&>(*config_to_use);
  if (composite_config.matcher == nullptr) return config_to_use;
  // Make a copy of the config and populate its merged_config_map.
  auto new_config = MakeRefCounted<CompositeFilter::Config>();
  new_config->matcher = composite_config.matcher;
  new_config->matcher->ForEachAction([&](const XdsMatcher::Action& action) {
    if (action.type() != CompositeFilter::ExecuteFilterAction::Type()) {
      return;
    }
    const auto& execute_filter_action =
        DownCast<const CompositeFilter::ExecuteFilterAction&>(action);
    auto& merged_configs = new_config->merged_config_map[&action];
    GRPC_CHECK(merged_configs.empty());
    for (const auto& [factory, filter_config] :
         execute_filter_action.filter_chain()) {
      merged_configs.push_back(factory->MergeConfigs(
          filter_config, /*virtual_host_override_config=*/nullptr,
          /*route_override_config=*/nullptr,
          /*cluster_weight_override_config=*/nullptr, transport_factory,
          blackboard));
    }
  });
  return new_config;
}

}  // namespace grpc_core
