import socket,time,pathlib
from pathlib import Path
assert Path.cwd().parent==Path('/tmp') and Path.cwd().name.startswith('y7-battery.')
while not Path('mon.sock').exists(): time.sleep(.1)
s=socket.socket(socket.AF_UNIX); s.settimeout(4)
s.connect('mon.sock'); s.recv(4096)
for n in range(650):
    try:
        s.sendall(f'screendump frame{n%16}.ppm\n'.encode('ascii'))
        time.sleep(.5)
        if not s.recv(8192): break
    except OSError: break
