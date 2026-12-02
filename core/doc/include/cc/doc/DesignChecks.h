#pragma once
#include "cc/doc/Regen.h"
namespace cc::doc {
// Rules live in extras.design_checks = {automatic: bool, rules: [...]}. Nothing below changes the document.
void validateDesignChecks(const Json& settings);
std::string checkedGeometryFingerprint(const RegenResult& model, const std::string& body);
Json evaluateDesignChecks(const RegenResult& model, const std::atomic<bool>* cancel = nullptr);
// One bounded worker for the application; latest model per document replaces queued work.
void scheduleDesignChecks(const std::string& scope, RegenResultPtr model, bool force = false);
Json designCheckStatus(const std::string& scope);
void forgetDesignChecks(const std::string& scope);
}
