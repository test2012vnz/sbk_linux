"""OTA LAB IPsec transport fixture. The peer and its ephemeral keys live in the test VM."""
import argparse
from contextlib import contextmanager
import json
import os
from pathlib import Path
import re
import secrets
import subprocess


PEER = 'sbk-t08-peer'
LINK = 'sbk-t08-vpn'
PEER_LINK = 'sbk-t08-wire'
LOCAL, REMOTE = '203.0.113.17', '203.0.113.18'
LOCAL_CONTROL, REMOTE_CONTROL = '203.0.113.19', '203.0.113.20'


def need(condition, message):
    if not condition:
        raise ValueError(message)


@contextmanager
def outage(ip, ping, wan_check):
    """Keep policy installed while removing only the peer's ESP states."""
    def run(prefix, args, label, *, check=True):
        try:
            result = subprocess.run([*prefix, *args], capture_output=True, timeout=4)
        except subprocess.TimeoutExpired:
            raise TimeoutError(label) from None
        if check and result.returncode:
            raise ValueError(f'{label} failed (exit {result.returncode})')
        return result

    def net(args, label, *, peer=False):
        return run([ip, '-n', PEER] if peer else [ip], args, label).stdout

    def reachable(source, target):
        result = run(ping, ['-n', '-I', source, '-c', '1', '-W', '1', target], 'LAB ICMP', check=False)
        need(result.returncode in (0, 1), 'LAB ICMP command failed')
        return result.returncode == 0

    net(['netns', 'add', PEER], 'create IPsec peer namespace')
    try:
        net(['link', 'add', LINK, 'type', 'veth', 'peer', 'name', PEER_LINK, 'netns', PEER], 'create IPsec veth')
        for peer, interface, addresses in ((False, LINK, (LOCAL, LOCAL_CONTROL)),
                                           (True, PEER_LINK, (REMOTE, REMOTE_CONTROL))):
            net(['link', 'set', interface, 'up'], 'start IPsec underlay', peer=peer)
            for address in addresses:
                net(['addr', 'add', address+'/28', 'dev', interface], 'assign IPsec LAB address', peer=peer)

        directions = ((LOCAL, REMOTE, '0x5350'), (REMOTE, LOCAL, '0x5351'))
        for source, target, spi in directions:
            key = '0x' + secrets.token_hex(20)
            for peer in (False, True):
                net(['xfrm', 'state', 'add', 'src', source, 'dst', target, 'proto', 'esp', 'spi', spi,
                     'mode', 'transport', 'aead', 'rfc4106(gcm(aes))', key, '128'], 'install LAB ESP state', peer=peer)
                direction = 'out' if (source == LOCAL) != peer else 'in'
                net(['xfrm', 'policy', 'add', 'dir', direction, 'src', source+'/32', 'dst', target+'/32',
                     'tmpl', 'src', source, 'dst', target, 'proto', 'esp', 'mode', 'transport', 'level', 'required'],
                    'install required ESP policy', peer=peer)

        need(wan_check() and reachable(LOCAL_CONTROL, REMOTE_CONTROL) and reachable(LOCAL, REMOTE),
             'working WAN, underlay and ESP are required before the VPN fault')
        counters = net(['-s', 'xfrm', 'state', 'list', 'nokeys'], 'read ESP counters').decode()
        packets = [int(value) for value in re.findall(r'(\d+)\(packets\)', counters)]
        need(len(packets) == 2 and min(packets) > 0, 'both ESP directions must carry packets')
        for source, target, spi in directions:
            net(['xfrm', 'state', 'delete', 'src', source, 'dst', target, 'proto', 'esp', 'spi', spi],
                'remove the peer ESP state', peer=True)
        need(not net(['xfrm', 'state', 'list', 'nokeys'], 'read removed peer states', peer=True).strip(),
             'peer ESP states survived the outage')
        need(not reachable(LOCAL, REMOTE) and reachable(LOCAL_CONTROL, REMOTE_CONTROL) and wan_check(),
             'VPN must fail while its underlay and WAN remain reachable')
        yield {'esp_packets': packets, 'peer_states_removed': True, 'protected_path_down': True,
               'underlay_reachable': True, 'wan_reachable': True}
        need(not reachable(LOCAL, REMOTE) and reachable(LOCAL_CONTROL, REMOTE_CONTROL) and wan_check(),
             'VPN outage and WAN must persist through confirmation')
    finally:
        for source, target, spi in ((LOCAL, REMOTE, '0x5350'), (REMOTE, LOCAL, '0x5351')):
            direction = 'out' if source == LOCAL else 'in'
            run([ip], ['xfrm','policy','delete','dir',direction,'src',source+'/32','dst',target+'/32'],
                'remove LAB policy', check=False)
            run([ip], ['xfrm','state','delete','src',source,'dst',target,'proto','esp','spi',spi],
                'remove LAB state', check=False)
        net(['netns', 'delete', PEER], 'delete IPsec peer namespace')


def native(ip, ping):
    need(os.geteuid() == 0 and Path('/proc/self/ns/net').readlink() != Path('/proc/1/ns/net').readlink(),
         'use a private native network namespace')
    subprocess.run([ip, 'link', 'set', 'lo', 'up'], check=True, timeout=4)
    def control():
        return subprocess.run([ping, '-c', '1', '-W', '1', '127.0.0.1'], capture_output=True,
                              timeout=4).returncode == 0
    with outage(ip, [ping], control) as result:
        print(json.dumps(result, sort_keys=True))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--native', action='store_true', required=True)
    parser.add_argument('--ip', default='/usr/sbin/ip')
    parser.add_argument('--ping', default='/usr/bin/ping')
    options = parser.parse_args()
    native(options.ip, options.ping)
