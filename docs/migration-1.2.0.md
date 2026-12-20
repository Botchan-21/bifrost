# Migrating from Bifröst 1.1.0 to 1.2.0

## What changed

`VK_KHR_timeline_semaphore` moves from registry class `impossible` to
`variant`. On drivers without native timeline semaphores (stock Vulkan 1.1
Mali), Bifröst now advertises the extension and the `timelineSemaphore`
feature in honest and compat modes, and emulates it:

- Timeline `VkSemaphore` handles are host state-machine objects with exact
  monotonic counter, host wait (any/all, timeout), host signal, and counter
  query semantics.
- Queue-submit waits become binary shadow-semaphore waits signaled by a
  per-device waiter thread once the counter is reached; already-reached
  waits are dropped.
- Queue-submit signals are applied by the waiter thread after an internal
  fence retires. The application fence is signaled by the waiter thread.
- Drivers with native timeline semaphores are untouched: every call passes
  through.

Requesting timeline semaphores in honest mode no longer fails
`vkCreateDevice` with `VK_ERROR_FEATURE_NOT_PRESENT`. Dynamic rendering and
extended dynamic state remain `impossible` until 1.3.0.

## Costs and limits, stated plainly

- One waiter thread per device plus pooled binary shadow semaphores
  (registry risk: `extra_thread`, `extra_memory`). Telemetry counters
  `timeline_waits_emulated`, `timeline_signals_emulated`, and
  `timeline_submit_translations` show how often the path runs (35 counters
  total).
- GPU timeline signals become visible to host waits when the internal fence
  retires and the waiter thread wakes, not at the exact GPU completion
  instant.
- The waiter thread submits to application queues under the layer submit
  mutex. Externally synchronized queue operations that bypass Bifröst
  (`vkQueuePresentKHR`, `vkQueueWaitIdle`) racing a pending timeline wait
  are not serialized by that mutex.
- Timeline semaphore import/export (`VK_KHR_external_semaphore`) is not
  emulated.
- **Device gate not yet run:** host tests prove the state machine and the
  translation logic against a fake driver; the timeline subset in the
  device test tier has not been run on real Mali hardware yet. Treat
  1.2.0 timeline support as host-proven, device-unproven until that gate
  passes on a physical device.

## Profiles

No profile schema change. Profiles may now declare
`{"id": "timeline_semaphore", "max_class": "variant"}` in `requires[]`;
bundled profiles do not require it yet.
