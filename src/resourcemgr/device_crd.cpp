#include "resourcemgr/device_crd.hpp"
#include "util/scope.hpp"
#include <glog/logging.h>

using namespace nlohmann::json_literals;
void from_json(const nlohmann::json& j, DeviceCRD& crd) {
    scope_fail complain([&j] { LOG(WARNING) << "when parsing device crd:\n" << j.dump(2); });
    j.at("packageName").get_to(crd.package);
    crd.version = semver::version(j.at("version").get<std::string>());
    j.at("kind").get_to(crd.kind);
    j.at("metadata").get_to(crd.metadata);
    if (j.contains("id")) { j.at("id").get_to(crd.id); }

    if (j.contains("description")) { crd.description = j.at("description").get<std::string>(); }
    auto jp = "/spec/schema/openAPIV3Schema"_json_pointer;
    j.at(jp).get_to(crd.openAPIV3Schema);
}

void to_json(nlohmann::json& j, const DeviceCRD& crd) {
    j["packageName"] = crd.package;
    j["version"] = crd.version.to_string();
    j["kind"] = crd.kind;
    j["metadata"] = crd.metadata;
    j["id"] = crd.id;
    if (crd.description.has_value()) { j["description"] = crd.description.value(); }
    j["spec"]["schema"]["openAPIV3Schema"] = crd.openAPIV3Schema;
}
