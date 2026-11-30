#pragma once

#include <stdint.h>

enum FlowEventOperation { FLOW_EVENT_SUBSCRIBE, FLOW_EVENT_UNSUBSCRIBE, FLOW_EVENT_EMIT };
typedef void (*FlowEventCallback)(const void* payload);

#ifdef __cplusplus
extern "C" {
#endif

void flow_events_reset(void);
void flow_event_dispatch(int operation, uint64_t key_type, uint64_t enum_value, const char* name, uint64_t length,
                         uint64_t signature, FlowEventCallback callback, const void* payload);

#ifdef __cplusplus
}
#endif
