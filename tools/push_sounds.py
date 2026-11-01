#!/usr/bin/env python3
"""Puts the sound files on the card of the round screen over its USB serial port, for a card that cannot be taken out.

The ambience app must be running (its console is the serial port). Each file goes in pieces of 1024 bytes: the
device answers PUT_OK, or PUT_ERR with the offset it wants, and the file is finished with sound_put_end. The files
land in the app's card folder under their own names; the app checks their hashes at the next sync, so a file that
went wrong is fetched again.

Run with the devkit's Python (it has pyserial):
    ~/.espressif/python_env/idf5.5_py3.9_env/bin/python tools/push_sounds.py --port /dev/cu.usbmodem14101 <folder>
The manifest.json goes last, so the card only lists the sounds once their files are all there.
"""
import argparse
import base64
import os
import re
import sys
import time

import serial

PIECE = 1024
REPLY = re.compile(r'\b(PUT_OK \d+|PUT_ERR [^\r\n]*|PUT_END_OK [^\r\n]*)')
SOUND = re.compile(r'^[a-z0-9][a-z0-9-]*(\.opus|\.bin|\.preview\.bin)$')


def ask(port, line, wait=15.0):
    """Sends one console line and returns the first PUT_ line that comes back."""
    port.reset_input_buffer()
    port.write((line + '\n').encode())
    deadline = time.time() + wait
    buf = ''
    while time.time() < deadline:
        chunk = port.read(256).decode('utf-8', 'replace')
        buf += chunk
        found = REPLY.search(buf)
        if found:
            return found.group(1)
    return 'PUT_ERR no answer'


def push_file(port, path, name):
    size = os.path.getsize(path)
    offset = 0
    with open(path, 'rb') as f:
        retries = 0
        while offset < size:
            f.seek(offset)
            piece = f.read(PIECE)
            reply = ask(port, f'sound_put {name} {offset} {base64.b64encode(piece).decode()}')
            if reply.startswith('PUT_OK'):
                offset = int(reply.split()[1])
                retries = 0
            elif reply.startswith('PUT_ERR offset'):
                offset = int(reply.split()[2])  # the device has this much; go on from there
            else:
                retries += 1
                if retries > 3:
                    raise SystemExit(f'{name}: {reply} at {offset}')
                time.sleep(1)
    reply = ask(port, f'sound_put_end {name} {size}')
    if not reply.startswith('PUT_END_OK'):
        raise SystemExit(f'{name}: {reply}')
    return size


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('folder', help='the folder with <id>.opus, <id>.bin, <id>.preview.bin and manifest.json')
    parser.add_argument('--port', required=True, help='the round screen, e.g. /dev/cu.usbmodem14101')
    args = parser.parse_args()

    listing = os.listdir(args.folder)
    names = sorted(n for n in listing if SOUND.match(n))
    if 'manifest.json' in listing:
        names.append('manifest.json')  # last: the card lists the sounds only once their files are there
    total = sum(os.path.getsize(os.path.join(args.folder, n)) for n in names)
    print(f'{len(names)} files, {total} bytes', flush=True)

    port = serial.Serial(args.port, 115200, timeout=0.2)
    port.write(b'\n')
    time.sleep(0.5)
    done = 0
    started = time.time()
    for i, name in enumerate(names, 1):
        size = push_file(port, os.path.join(args.folder, name), name)
        done += size
        rate = done / max(1.0, time.time() - started) / 1024
        print(f'[{i}/{len(names)}] {name} {size} bytes, {done * 100 // total}% at {rate:.0f} KB/s', flush=True)
    port.close()
    print('all files are on the card', flush=True)


if __name__ == '__main__':
    sys.exit(main())
