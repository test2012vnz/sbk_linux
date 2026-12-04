"""Bounded LAB observation after source confirmation; never native authority."""
import time

RECOVERY_SECONDS = 6
MAX_INCIDENTS = 16


class InstalledHealth:
    def __init__(self, gateway, memory, emit, expected_pids, clock=time.monotonic, failure_observer=None):
        self.gateway, self.memory, self.emit, self.clock = gateway, memory, emit, clock
        self.failure_observer = failure_observer
        self.processes = self.identities()
        self.until = None
        self.started = None
        self.incidents = 0
        if {name: identity[0] for name, identity in self.processes.items()} != expected_pids:
            self.fail('source process changed after native confirmation')

    def identities(self):
        state = self.gateway.snapshot()
        result = {}
        for name in ('manager', 'runtime', 'connector'):
            row = state.get(name, {})
            pid, restarts = row.get('pid'), row.get('restarts')
            if type(pid) is not int or pid <= 1 or type(restarts) is not int or restarts < 0:
                raise AssertionError('source process identity unavailable: ' + name)
            result[name] = (pid, restarts)
        return result

    def diagnostic(self, event, reason):
        # Health reports contain fixed bool checks, scope hashes/IDs and no config.
        services = {}
        for name, row in self.gateway.snapshot().items():
            if name not in self.processes: continue
            health = row.get('health', {})
            checks = health.get('checks', {})
            services[name] = {'pid': row.get('pid'), 'restarts': row.get('restarts'),
                'ready': row.get('ready'), 'health_state': str(health.get('state'))[:64],
                'health_reason': str(health.get('reason'))[:64],
                'age_ms': health.get('age_ms'),
                'failed_checks': sorted(str(key)[:32] for key, value in checks.items() if value is False)[:16]}
        now = self.clock()
        self.emit({'event': event, 'reason': reason, 'incident': self.incidents,
            'elapsed_ms': 0 if self.started is None else max(0, int((now-self.started)*1000)),
            'recovery_limit_ms': RECOVERY_SECONDS*1000, 'services': services,
            'native_authority': False, 'production_admission': False})

    def fail(self, reason):
        self.diagnostic('uboot_generation_service_health_failure', reason)
        # The decision is final before probes. A probe cannot extend the cutoff,
        # restore trust, or replace the original failure with its own exception.
        if self.failure_observer is not None:
            try: self.failure_observer(self.gateway)
            except Exception as error:
                self.emit({'event': 'uboot_generation_failure_probe_error', 'error': type(error).__name__})
        raise AssertionError(reason)

    def tick(self):
        self.gateway.drain(0.05); self.memory.sample()
        if self.gateway.child.poll() is not None: self.fail('source supervisor exited')
        if self.identities() != self.processes: self.fail('source service process changed')
        now = self.clock()
        # A healthy report observed at/after cutoff does not rescue an outage.
        if self.until is not None and now >= self.until: self.fail('source health recovery deadline')
        healthy = self.gateway.health().get('trial_candidate') is True
        if healthy:
            if self.until is not None:
                self.diagnostic('uboot_generation_service_health_recovered', 'trial_candidate_restored')
            self.until = self.started = None
            return True
        if self.until is None:
            self.incidents += 1
            self.started, self.until = now, now + RECOVERY_SECONDS
            if self.incidents > MAX_INCIDENTS: self.fail('source health incident quota')
            self.diagnostic('uboot_generation_service_health_wait', 'trial_candidate_unavailable')
        return False

    def settled(self):
        while not self.tick(): pass  # drain() supplies the bounded wait.
