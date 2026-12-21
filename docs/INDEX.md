# FastC documentation

| Task | Start here |
| --- | --- |
| Build, run, export or release an applet | [README](../README.md) · [Self-hosted updates](AUTO_UPDATER_GUIDE.md) |
| Edit and reload a Guest, drive ManagerC or replay input | [Workflow](WORKFLOW.md) · [Recovery contract](RECOVERY_CONTRACT.md) |
| Inspect headlessly, debug a crash or change HostAPI | [Agent reference](AGENTS.md) · [Repository rules](../AGENTS.md) |
| Build or change UI | [UI guide](UI.md) · [Core API](../include/fastc.h) · [Composite widgets](../include/fastc_widgets.h) |
| Measure performance | [Benchmarks](BENCHMARKS.md) |
| Plan native scenarios, test tiers and lean CI toolchains | [Verification roadmap](NATIVE_TEST_PLAN.md) (proposed) · [Testing speedup plan](TEST_SPEEDUP_PLAN.md) (in progress) |

## Background, not runtime contracts

- Design: [Host/Guest](HOST_GUEST.md), [module milestone](HOST_MODULE_MILESTONE.md), [hot reload](HOT_RELOAD_ARCHITECTURE.md), [reload discipline](RELOAD_DISCIPLINE.md), [reload remedies](RELOAD_REMEDIES.md).
- UI: [hashless identity](HASHLESS_IMGUI.md), [Guest API plan](GUEST_API_PLAN.md), [ManagerC design](UI_DESIGN_SYNTHESIS.md).
- Reviews: [MusicPlayer](MUSICPLAYER_AAR.md), [compatibility](COMPATIBILITY_AUDIT.md), [testing and CI](TESTING_AND_CI_AUDIT.md), [updater research](AUTO_UPDATER_RESEARCH.md).
- Pilots: [agent iteration](AGENT_PILOT.md), [ManagerC](MANAGERC_PILOT.md).
