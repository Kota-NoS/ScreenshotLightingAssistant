# SLA tool window API V1

An SKSE plugin can optionally look up `SLA_ToolWindowV1` in the loaded `ScreenshotLightingAssistant.dll` with `GetModuleHandleW` and `GetProcAddress`. The exported C function has the signature `int SLA_ToolWindowV1(int action) noexcept`. Call it from a SKSE Menu Framework UI callback. An unavailable module or export should leave the calling mod usable.

| Action | Operation |
| --- | --- |
| 0 | Query the current window state. |
| 1 | Open a closed window on the left. An already open window keeps its position. |
| 2 | Close the window. |
| 3 | Temporarily hide the open window for capture. |
| 4 | Show the window again after action 3, keeping its position and open panels. |

| Result | State |
| --- | --- |
| -1 | SLA's window is unavailable. |
| 0 | The window is closed or temporarily hidden. |
| 1 | The window is open. |
| 2 | Free Light screen placement is active. The caller can pause its camera controls and try again after placement. |

Opening, closing and hiding the panel preserve the current lighting. Only resume a window your mod hid, and close it on exit if your mod opened it. SLA uses the same lighting session for every caller. The action numbers and results match the earlier lighting bridge API.
