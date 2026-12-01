#include "events.h"
#include "runtime.h"

#include <stdio.h>
#include <stdlib.h>

typedef struct Subscription {
    uint64_t type;
    uint64_t value;
    const char* name;
    uint64_t length;
    uint64_t signature;
    FlowEventCallback callback;
    struct Subscription* next;
} Subscription;

static Subscription* subscriptions;
static unsigned delivery_depth;

void flow_events_reset(void)
{
    subscriptions = NULL;
    delivery_depth = 0;
}

static int matches(const Subscription* item, uint64_t type, uint64_t value, const char* name, uint64_t length)
{
    return item->type == type && (type ? item->value == value : flow_equal_string(item->name, item->length, name, length));
}

static void event_error(const char* message)
{
    fprintf(stderr, "FlowLang runtime error: %s\n", message);
    exit(EXIT_FAILURE);
}

void flow_event_dispatch(int operation, uint64_t key_type, uint64_t enum_value, const char* name, uint64_t length,
                         uint64_t signature, FlowEventCallback callback, const void* payload)
{
    Subscription** link = &subscriptions;
    size_t count = 0;
    while (*link) {
        Subscription* item = *link;
        if (matches(item, key_type, enum_value, name, length)) {
            if (operation == FLOW_EVENT_UNSUBSCRIBE) {
                if (!callback || item->callback == callback) {
                    *link = item->next;
                    continue;
                }
            } else {
                if (signature != item->signature)
                    event_error("Event payload type differs from the subscribed handler's parameter.");
                if (operation == FLOW_EVENT_SUBSCRIBE && item->callback == callback)
                    return;
                ++count;
            }
        }
        link = &item->next;
    }
    if (operation == FLOW_EVENT_SUBSCRIBE) {
        Subscription* item = flow_allocate(sizeof(Subscription));
        *item = (Subscription){key_type, enum_value, name, length, signature, callback, NULL};
        *link = item;
    } else if (operation == FLOW_EVENT_EMIT && count) {
        if (delivery_depth >= 256)
            event_error("Event delivery exceeded 256 synchronous emissions.");
        FlowEventCallback* snapshot = flow_allocate(count * sizeof(FlowEventCallback));
        size_t next = 0;
        for (Subscription* item = subscriptions; item; item = item->next)
            if (matches(item, key_type, enum_value, name, length))
                snapshot[next++] = item->callback;
        ++delivery_depth;
        for (size_t i = 0; i < count; ++i)
            snapshot[i](payload);
        --delivery_depth;
    }
}
