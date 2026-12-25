# Analytics library (`sbk::edge::analytics`)

Pure C++20 stateless analytics evaluators operating on immutable canonical
`sbk::edge::domain::DeviceSnapshot` views.

## Scope

- `pv_deviation.hpp`: peer-group normalized PV active-power deviation evaluator
  (`kW/kWp` vs peer median) and canonical `dc.mppt.power` channel deviation
  evaluator for MX06 live LAB.
- Depends only on `sbk::edge::domain` and `sbk_edge_build_options`.
- No database, IPC, transport, persistent configuration, or control side effects.
