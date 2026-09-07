"""Drive the BENCO phone's CDC command line directly, for unattended bench runs.

No pyserial dependency -- raw termios. Needs membership of the `uucp` group (the
tty is root:uucp) or the port open will fail with EACCES.

    from phone import Phone, measure
    p = Phone()
    p.cmd('DECLICK OFF'); p.cmd('RATE 48000'); p.cmd('DSTRESS 100')
    m = measure(p, 90)          # clears counters, waits, reads -> parsed dict
    print(m['rms'], m['hi14_mf'], m['bins'])

Hard-won rules for anything built on this (see CLAUDE.md for the full write-up):
  * Machine-time the windows. Hand timing is not reproducible.
  * Hold rms at the noise floor and only count buckets well ABOVE log2(rms), or
    the click count is a loudness meter rather than an error metric.
  * Reject windows whose rms exceeds ~3x the floor -- an absolute threshold is
    wrong because the floor is rate-dependent (0.03 %FS at 24 kHz, 0.14 at 48).
  * Alternate sweep direction between reps. Interleaving alone does not cancel a
    within-rep time drift; it maps straight onto setting order.
  * Prefer a difference of two back-to-back windows over comparing absolute
    levels across time -- true silence is not available on this bench.
"""
import os, termios, select, time, re

class Phone:
    def __init__(self, dev='/dev/ttyACM0'):
        self.fd = os.open(dev, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
        a = termios.tcgetattr(self.fd)
        a[0] = 0            # iflag: no CR/NL munging, no flow control
        a[1] = 0            # oflag: raw
        a[3] = 0            # lflag: no canonical, no echo
        a[6] = list(a[6]); a[6][termios.VMIN] = 0; a[6][termios.VTIME] = 0
        termios.tcsetattr(self.fd, termios.TCSANOW, a)
        time.sleep(0.3); self.read_idle(0.3)

    def read_idle(self, quiet=0.4, timeout=8.0):
        buf = b''; last = time.time(); t0 = time.time()
        while True:
            r,_,_ = select.select([self.fd], [], [], 0.05)
            if r:
                try:
                    d = os.read(self.fd, 4096)
                except BlockingIOError:
                    d = b''
                if d: buf += d; last = time.time()
            if buf and time.time()-last > quiet: break
            if time.time()-t0 > timeout: break
        return buf.decode('utf-8','replace')

    def cmd(self, s, quiet=0.4, timeout=8.0):
        os.write(self.fd, (s+'\r').encode())
        return self.read_idle(quiet, timeout)

    def close(self):
        os.close(self.fd)

MIC_RE  = re.compile(r'MIC fs=(\d+) \(meas (\d+)\) blocks=(\d+).*?rms=\d+ \(([\d.]+)%FS\) ovr=(\d+) drop=(\d+)', re.S)
CLK_RE  = re.compile(r'clicks=(\d+) \(([\d.]+)/s, (\d+)/Mframe\) max=(\d+)')
AMP_RE  = re.compile(r'amp log2:((?: \d+:\d+)*)')

def parse_mic(txt):
    m = MIC_RE.search(txt); c = CLK_RE.search(txt); a = AMP_RE.search(txt)
    if not (m and c): return None
    bins = {}
    if a and a.group(1).strip():
        for tok in a.group(1).split():
            k,v = tok.split(':'); bins[int(k)] = int(v)
    blocks = int(m.group(3)); frames = blocks*32
    hi = sum(v for k,v in bins.items() if k >= 14)
    return dict(fs=int(m.group(1)), meas=int(m.group(2)), blocks=blocks, frames=frames,
                rms=float(m.group(4)), overruns=int(m.group(5)), dropped=int(m.group(6)),
                clicks=int(c.group(1)),
                per_mf=int(c.group(3)), maxdev=int(c.group(4)), bins=bins,
                hi14=hi, hi14_mf=hi/frames*1e6 if frames else 0.0)

def measure(ph, secs):
    ph.cmd('MIC')                 # clear counters
    time.sleep(secs)
    return parse_mic(ph.cmd('MIC'))
