"""net_tcp_test.py [a.b.c.d:port] : compiles tests/net_tcp_test.c alone and runs it (runtime/net_tcp.h: the connection to the game server of Online Ranked). CC = another compiler."""
import os, shutil, subprocess, sys, tempfile
H = os.path.dirname(os.path.abspath(__file__)); W = os.name == 'nt'
cc = os.environ.get('CC') or next((c for c in (['C:/llvm-9.0.0/bin/clang.exe', 'clang'] if W else ['cc', 'clang', 'gcc']) if shutil.which(c)), None)
if not cc: sys.exit('no C compiler')
d = tempfile.mkdtemp(prefix='net_tcp_'); exe = os.path.join(d, 'net_tcp_test' + ('.exe' if W else ''))
try:
    r = subprocess.run([cc, '-O1', '-Wall', os.path.join(H, 'net_tcp_test.c'), '-o', exe] + (['-lws2_32'] if W else []))
    sys.exit(r.returncode or subprocess.run([exe] + sys.argv[1:]).returncode)
finally: shutil.rmtree(d, ignore_errors=True)
