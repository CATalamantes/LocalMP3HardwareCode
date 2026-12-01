#!/usr/bin/env python3
"""Owner-run setup. Never invoked automatically by the application."""
import argparse
import json
import os
from pathlib import Path
import secrets
import socket
import subprocess

parser = argparse.ArgumentParser()
parser.add_argument('--music', default=str(Path.home() / 'Music'))
parser.add_argument('--state', default=str(Path.home() / '.local/state/cta2000'))
parser.add_argument('--hostname', default=socket.gethostname() + '.local')
parser.add_argument('--development-enrollment', action='store_true')
args = parser.parse_args()
os.umask(0o077)
state = Path(args.state).resolve()
state.mkdir(parents=True, exist_ok=True, mode=0o700)
config_path = state / 'config.json'
if config_path.exists():
    raise SystemExit('Configuration exists; refusing to replace device identity or trust.')
if not all(c.isalnum() or c in '.-' for c in args.hostname):
    raise SystemExit('Invalid hostname')
certificate, private_key = state / 'device.pem', state / 'device.key'
subprocess.run(['openssl', 'req', '-x509', '-newkey', 'rsa:2048', '-nodes',
                '-keyout', str(private_key), '-out', str(certificate), '-days', '825',
                '-subj', '/CN=' + args.hostname,
                '-addext', 'subjectAltName=DNS:' + args.hostname,
                '-addext', 'extendedKeyUsage=serverAuth'], check=True,
               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
Path(args.music).expanduser().mkdir(parents=True, exist_ok=True)
config = dict(device_id=secrets.token_hex(16), music_directory=str(Path(args.music).expanduser().resolve()),
              database=str(state / 'library.db'), certificate=str(certificate),
              private_key=str(private_key), trust_file=str(state / 'trust.json'),
              enrollment_file=str(state / 'enrollment.json'), passkey_file=str(state / 'passkey'),
              base_uri='https://' + args.hostname + ':8443', listen='0.0.0.0', port=8443,
              development_enrollment=args.development_enrollment)
config_path.write_text(json.dumps(config, indent=2) + '\n')
config_path.chmod(0o600)
(state / 'enrollment.json').write_text('{}')
print('Created private configuration at', config_path)
print('No service enabled, network changed, or companion enrolled.')
