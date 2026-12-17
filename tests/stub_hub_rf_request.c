/* hub_cmd.c's hub_rf_request() for tests that link hw_action.c without hub_cmd.c: it records the
 * request (the remote's IR emitter, IR_PORT_REMOTE, goes to hub_rf this way) and answers
 * g_stub_hub_rf_status (202 by default). */
#include <stdio.h>
#include <string.h>

int g_stub_hub_rf_status = 202;
int g_stub_hub_rf_calls;
char g_stub_hub_rf_path[128];
char g_stub_hub_rf_body[4096];

int hub_rf_request(const char *method, const char *path, const char *body) {
    (void)method;
    g_stub_hub_rf_calls++;
    snprintf(g_stub_hub_rf_path, sizeof(g_stub_hub_rf_path), "%s", path ? path : "");
    snprintf(g_stub_hub_rf_body, sizeof(g_stub_hub_rf_body), "%s", body ? body : "");
    return g_stub_hub_rf_status;
}
