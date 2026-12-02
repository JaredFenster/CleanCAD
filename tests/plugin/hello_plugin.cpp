// A C++ plugin for the tests (tests/app/addins_ui.py), and the smallest example of one: a command that adds a parameter.

#include "cc/ui/Plugin.h"

static void addParameter(void* user)
{
    auto* host = static_cast<CleanCADHost*>(user);
    int ok = 0;
    const char* result = host->apply(host->context, "param.add", "{\"name\": \"from_plugin\", \"expression\": \"12 mm\"}", &ok);
    host->status(host->context, ok ? "The plugin added a parameter" : result);
}

CC_PLUGIN_API int cleancad_plugin_version()
{
    return CLEANCAD_PLUGIN_VERSION;
}

CC_PLUGIN_API void cleancad_plugin_start(CleanCADHost* host)
{
    host->add_command(host->context, "hello_plugin_add", "Hello Plugin", "scripts", addParameter, host);
}
