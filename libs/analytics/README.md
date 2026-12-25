# Analytics library (`sbk::edge::analytics`)

Pure C++20 stateless analytics evaluators operating on immutable canonical
`sbk::edge::domain::DeviceSnapshot` views.

## Scope

- `pv_deviation.hpp`: peer-group normalized PV active-power deviation evaluator
  (`kW/kWp` vs peer median) and canonical `dc.mppt.power` channel deviation
  evaluator for MX06 live LAB.
- `demand_ledger.hpp`: fixed UTC demand window integrator and cumulative energy
  counter ledger with rollover/reset/reboot/clock-jump handling and meter
  reconciliation for MX09 (GAP11 / MKT-T10).
- Depends only on `sbk::edge::domain` and `sbk_edge_build_options`.
- No database, IPC, transport, persistent configuration, or control side effects.
