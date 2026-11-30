#include "ui/skin_definition.h"

namespace ui::skin {

BuildResult buildAndValidate(const Definition& definition, BuildContext& context,
                             ValidationIssue* issue) {
    if (definition.api_version != Adapter::kApiVersion) {
        return BuildResult::IncompatibleApi;
    }
    if (!definition.id || !definition.id[0] || !definition.build || !context.root ||
        !context.display) {
        return BuildResult::InvalidDefinition;
    }
    context.adapter.clear();
    if (!definition.build(context)) return BuildResult::BuildFailed;
    if (!context.adapter.validate(context.capabilities, issue)) {
        return BuildResult::MissingBinding;
    }
    return BuildResult::Ok;
}

} // namespace ui::skin
