#include "../nodes/ai_bridge.h"

#include <stdio.h>
#include <string.h>

int main(void)
{
    message_t request;
    message_t response;
    char line[1024];
    int failures = 0;
    memset(&request, 0, sizeof(request));
    request.id = 42;
    request.type = EV_FLIGHT_DELAY;
    snprintf(request.origin, sizeof(request.origin), "%s", "FLIGHTS");
    snprintf(request.flight, sizeof(request.flight), "%s", "TU701");
    snprintf(request.payload, sizeof(request.payload),
             "value=20;delay=20;connections=35;time_left=35;"
             "gate_distance=600;security_wait=18");

    if (ai_message_to_request(&request, line, 64) >= 0) failures++;
    if (ai_message_to_request(&request, line, sizeof(line)) < 0) failures++;
    if (strstr(line, "\"id\":42") == NULL ||
        strstr(line, "\"flight\":\"TU701\"") == NULL ||
        strstr(line, "\"delay\":20") == NULL) failures++;

    if (ai_response_to_message(
            "{\"id\":42,\"flight\":\"TU701\",\"risk\":0.87,"
            "\"inference_ms\":2.4,\"ts\":123456789}", &response) != 0) failures++;
    if (response.id != 42 || response.type != EV_AI_RESULT ||
        strcmp(response.origin, "AI") != 0 ||
        strncmp(response.payload, "risk=", 5) != 0) failures++;

    if (ai_response_to_message("{bad json}", &response) == 0) failures++;
    if (ai_response_to_message(
            "{\"id\":42,\"flight\":\"TU701\",\"risk\":2.0,"
            "\"inference_ms\":2.4}", &response) == 0) failures++;

    printf("ai_bridge_test: %s failures=%d request=%s",
           failures == 0 ? "PASS" : "FAIL", failures, line);
    return failures == 0 ? 0 : 1;
}
