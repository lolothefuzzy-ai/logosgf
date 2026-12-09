"""maxrss.py <out file> cmd args... : run cmd, pass its stdout/stderr through, write its peak RSS (MB) to <out file>."""
import resource, subprocess, sys
r = subprocess.run(sys.argv[2:])
open(sys.argv[1], "w").write("%.1f" % (resource.getrusage(resource.RUSAGE_CHILDREN).ru_maxrss / 1024.0))
sys.exit(r.returncode)
