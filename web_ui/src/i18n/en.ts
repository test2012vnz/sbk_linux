export default {
  app: { name: 'SBK Edge Gateway', language: 'Language', logout: 'Sign out', role: 'Role' },
  nav: { dashboard: 'Dashboard', ports: 'Ports', devices: 'Devices', control: 'Control', history: 'History', network: 'Network & VPN', alarms: 'Alarms', system: 'System' },
  common: { loading: 'Loading…', retry: 'Retry', refresh: 'Refresh', save: 'Save', cancel: 'Cancel', confirm: 'Confirm', none: 'None', noPermission: 'Your role does not allow this action', yes: 'Yes', no: 'No' },
  err: { unauthorized: 'Session expired', forbidden: 'Permission denied', rate_limited: 'Too many requests, try again later', conflict: 'Conflict: data changed, reload', http: 'Server error', network: 'Cannot reach the gateway', timeout: 'Request timed out', unavailable: 'Data unavailable' },
  quality: { GOOD: 'GOOD', STALE: 'STALE', BAD: 'BAD', UNAVAILABLE: 'UNAVAILABLE', age: 'age' },
  apply: { saved: 'Saved', applied: 'Applied', pending: 'Pending', failed: 'Failed' },
  stage: { accepted: 'Accepted', dispatched: 'Dispatched', readback_verified: 'Readback verified', effect_observed: 'Effect observed', pending: 'pending', done: 'done', failed: 'failed', unknown: 'unknown' },
  login: { title: 'Sign in', username: 'Username', password: 'Password', submit: 'Sign in', failed: 'Sign-in failed' },
  dash: { title: 'Overview', pv: 'PV', pcc: 'PCC', load: 'Load', bess: 'BESS', alarms: 'Active alarms', uplink: 'Uplink', vpn: 'VPN' },
  ports: { title: 'Ports', rs485: 'RS485', ethernet: 'Ethernet', digital_inputs: 'Digital inputs', digital_outputs: 'Digital outputs', analog_inputs: 'Analog inputs', can_buses: 'CAN', empty: 'No ports of this type', usable: 'Usable', unusable: 'Unavailable / stale', carrier: 'Carrier', profile: 'Profile' },
  devices: { title: 'Devices', bus: 'Bus', profile: 'Profile', poll: 'Polling', empty: 'No devices' },
  control: { title: 'Control', target: 'Target', setpoint: 'Setpoint (kW)', send: 'Send command', confirmTitle: 'Confirm control command', confirmBody: 'The command will be sent to the field device.', stages: 'Command stages', refresh: 'Refresh stages' },
  history: { title: 'History', series: 'Series', from: 'From (UTC)', to: 'To (UTC)', load: 'Load', next: 'Next page', prev: 'Previous page', end: 'End of data', page: 'Page', empty: 'No rows', time: 'Time (UTC)', value: 'Value' },
  net: { title: 'Network & VPN', wan: 'WAN', lan: 'LAN', unused: 'Unused', role: 'Role', mode: 'Mode', address: 'Address', prefix: 'Prefix', gateway: 'Gateway', apply: 'Apply', revision: 'Revision', confirmTitle: 'Apply network settings', confirmBody: 'Applying can interrupt the connection. A rollback timer protects the management link.', invalidAddress: 'Invalid IPv4 address', invalidPrefix: 'Prefix must be 1–32', invalidGateway: 'Invalid gateway', duplicateRole: 'Only one port may be WAN', conflictMsg: 'Configuration changed elsewhere (revision conflict). Reload and retry.', ipsec: 'IPsec', sas: 'Child SAs', cert: 'Certificate expires', failover: 'Failover', active: 'Active uplink' },
  alarms: { title: 'Alarms', ack: 'Acknowledge', acked: 'Acknowledged', empty: 'No active alarms' },
  system: { title: 'System', ota: 'OTA', backup: 'Configuration backup', preview: 'Preview backup', password: 'Change password', current: 'Current password', next: 'New password', change: 'Change', support: 'Support sessions', done: 'Done' }
}
