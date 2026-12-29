"""Python's downloads on a player's PC (the installer, its updates, the codecs), through curl when Python refuses the server's certificate.

Windows keeps old certificates, some of them over, between a site's own and its root. Python takes the one it finds and says
"certificate has expired"; Windows, and curl.exe with it, finds the good one. Only the standard library is used."""
import http.client
import os
import re
import shutil
import ssl
import subprocess
import urllib.error
import urllib.parse
import urllib.request

CHECK_DATE = "Check your PC's date and time."
CHECK_NET = "Check your internet connection, then try again."
OVER = re.compile(r"SEC_E_CERT_EXPIRED|0x80090328|certificate (has expired|is not yet valid)")


class Refused(urllib.error.URLError):
    """Python refused the certificate and curl did not bring the file either: its words are for the player."""
    def __str__(self):
        return str(self.reason)


def cert_refused(e):
    """e is Python refusing a server's certificate (CERTIFICATE_VERIFY_FAILED). Python reads Windows'
    root certificates as they are, while Windows fetches a root it lacks only when its own programs
    ask; an antivirus that looks inside HTTPS adds a root Python may not take either."""
    return isinstance(getattr(e, "reason", e), ssl.SSLCertVerificationError) or "CERTIFICATE_VERIFY_FAILED" in str(e)


def curl():
    """curl.exe (in Windows 10 1803 and later; its HTTPS is Windows' own, which fetches missing roots)."""
    system = os.path.join(os.environ.get("SystemRoot", r"C:\Windows"), "System32", "curl.exe")   # (first: another curl may
    return system if os.path.isfile(system) else shutil.which("curl.exe") or shutil.which("curl")     # carry its own roots)


class CurlAnswer:
    """What curl brings, read as urllib.request.urlopen's answer is: status, headers, url (after redirects), read()."""
    def __init__(self, req, timeout):
        self.url, wait = req.full_url, str(max(1, int(timeout)))
        # (these alone: a program's command line can be read by others, so nothing secret ever goes there)
        said = [x for k, v in req.header_items() if k.lower() in ("user-agent", "accept", "range") for x in ("--header", f"{k}: {v}")]
        # (-q, first: no .curlrc of the player's, which could turn the check of the certificates off)
        # (the launcher's SSL_CERT_FILE, PythonRoots.cs, adds two roots to Python's list; a curl made with OpenSSL would trust those two alone)
        env = {k: v for k, v in os.environ.items() if k.upper() != "SSL_CERT_FILE" or not v.endswith("isrg_roots.pem")}
        self._p = subprocess.Popen([curl(), "-q", "--silent", "--show-error", "--include", "--suppress-connect-headers", "--location",
                                    "--max-redirs", "10", "--globoff", "--proto", "=http,https", "--connect-timeout", wait,
                                    "--speed-limit", "1", "--speed-time", wait, *said, "--url", self.url],
                                   stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=env)
        try:
            while True:   # (the headers of each redirect, then the file's own)
                first = re.match(rb"HTTP/[\d.]+ (\d{3})(.*)", self._p.stdout.readline())
                if not first:
                    self._over()
                    raise Refused(f"{self._host()}: {CHECK_NET}")
                self.status, self.reason = int(first[1]), first[2].decode("latin-1").strip()
                self.headers = http.client.parse_headers(self._p.stdout)
                if 300 <= self.status < 400 and self.headers.get("Location"):
                    self.url = urllib.parse.urljoin(self.url, self.headers["Location"])
                elif self.status >= 200:
                    break
            if self.status >= 300:
                raise urllib.error.HTTPError(self.url, self.status, self.reason, self.headers, None)
        except BaseException:
            self.close()
            raise

    def _host(self):
        return urllib.parse.urlsplit(self.url).hostname or self.url

    def _over(self):
        """curl has ended: an error if it did not bring all of it"""
        said = " ".join(self._p.stderr.read().decode("utf-8", "replace").split())
        if self._p.wait():
            raise Refused(f"{self._host()}: {CHECK_DATE}" if OVER.search(said) else f"{self._host()} ({said[:120]}): {CHECK_NET}")

    def read(self, n=-1):
        n = -1 if n is None else n
        data = self._p.stdout.read(n)
        if (n < 0 or len(data) < n) and not self._p.stderr.closed:
            self._over()
        return data

    def close(self):
        if self._p.poll() is None:
            self._p.kill()
        self._p.stdout.close()
        self._p.stderr.close()
        self._p.wait()

    def __enter__(self):
        return self

    def __exit__(self, *a):
        self.close()


def open_url(req, timeout, context=None):
    """urllib.request.urlopen, and through curl when Python refuses the server's certificate: the certificate is checked by
    curl then (never not at all), and who asked still checks the file (SHA-256, MD5)."""
    try:
        return urllib.request.urlopen(req, timeout=timeout, **({"context": context} if context else {}))
    except OSError as e:
        req = req if isinstance(req, urllib.request.Request) else urllib.request.Request(req)
        if not cert_refused(e) or req.data is not None or not curl():
            raise
    return CurlAnswer(req, timeout)


def save(url, dst, timeout=120):
    """urllib.request.urlretrieve through open_url; a file that stops half way is an error"""
    with open_url(url, timeout) as r, open(dst, "wb") as f:
        shutil.copyfileobj(r, f, 1 << 20)
        want = r.headers.get("Content-Length")
        if want and f.tell() != int(want):
            raise urllib.error.URLError(f"only {f.tell()} of {want} bytes came")
