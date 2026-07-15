# ER-X DNSPod IPv6 DDNS

A lightweight IPv6 DDNS client for Ubiquiti EdgeRouter X. It detects the
router's current public IPv6 address and calls DNSPod `ModifyDynamicDNS` using
Tencent Cloud TC3 request signing.

The repository does not store a real domain, record ID, IP detection endpoint,
or credentials. Site-specific values live only in a local ignored config file.

## Project layout

```text
src/                 C source
scripts/             EdgeOS launcher
config/              Build and credential examples
Makefile              Local and cross-build entry point
```

## Configuration

Copy the build configuration template. The destination is ignored by Git:

```sh
cp config/config.mk.example config/config.mk
```

Set every value in `config/config.mk`:

```make
DDNS_DOMAIN = replace-me
DDNS_SUBDOMAIN = replace-me
DDNS_RECORD_LINE = replace-me
DDNS_RECORD_ID = 0
DDNS_IP_CHECK_URL = replace-me
```

The IP detection URL must use HTTPS and return a plain-text global IPv6
address.

## Build

The build requires libcurl, OpenSSL libcrypto, and a MIPS little-endian
cross-toolchain suitable for the target router:

```sh
make \
  CC=mipsel-linux-gnu-gcc \
  STRIP=mipsel-linux-gnu-strip \
  ARCH_FLAGS='-march=mips32r2 -mabi=32 -mhard-float'
make strip \
  CC=mipsel-linux-gnu-gcc \
  STRIP=mipsel-linux-gnu-strip \
  ARCH_FLAGS='-march=mips32r2 -mabi=32 -mhard-float'
```

Build output is written to `build/`. EdgeOS 2.x commonly requires a Debian
Stretch-era glibc, libcurl, and OpenSSL 1.0.2 ABI. Do not link the target binary
directly against a modern OpenSSL 3 runtime.

## Commands

```text
--print-ip   Print the detected public IPv6 address only
--dry-run    Print the JSON payload without calling DNSPod
--force      Ignore the production state cache and update
--verbose    Print detailed progress
```

The production binary checks the public address on every run, skips DNSPod
when the address is unchanged, and forces a refresh every 24 hours. Successful
state is stored in `/config/dnspod-ddns/last`.

## Status checks

Production state is stored under `/config/dnspod-ddns/`. The generic build uses
`last`, while record-specific builds may use a name ending in `.last`.

List the available state files:

```sh
sudo ls -la /config/dnspod-ddns/
sudo ls -l /config/dnspod-ddns/*.last 2>/dev/null || true
```

Read the generic state file or a record-specific state file:

```sh
sudo cat /config/dnspod-ddns/last
sudo cat /config/dnspod-ddns/*.last 2>/dev/null || true
```

Each state record contains the Unix timestamp of the last successful DNSPod
update followed by the IPv6 address:

```text
TIMESTAMP IPV6_ADDRESS
```

Run an immediate verbose check and inspect its exit status:

```sh
sudo ~/ddns/dnspod-ddns-run.sh --verbose
echo $?
```

Exit status `0` means the check succeeded or the cached address was still
current. A non-zero status means address detection, signing, or the DNSPod
request failed. Verify the scheduler and cron service with:

```sh
show configuration commands | grep dnspod-ddns
systemctl is-active cron
```

Finally, verify the published record from another machine:

```sh
dig +short AAAA YOUR_HOSTNAME
```

## Deployment

Replace `USER` and `ERX_ADDRESS` with local values:

```sh
ssh USER@ERX_ADDRESS 'mkdir -p ~/ddns && chmod 700 ~/ddns'
scp build/dnspod-ddns-demo \
    build/dnspod-ddns-prod \
    scripts/dnspod-ddns-run.sh \
    USER@ERX_ADDRESS:~/ddns/
scp ~/.dnspod/credential USER@ERX_ADDRESS:~/ddns/credential
ssh USER@ERX_ADDRESS \
    'chmod 700 ~/ddns/dnspod-ddns-* ~/ddns/dnspod-ddns-run.sh && chmod 600 ~/ddns/credential'
```

The credential file accepts either `secret_id` / `secret_key` or the Tencent
Cloud environment variable names shown in `config/credential.example`.

```sh
~/ddns/dnspod-ddns-demo --print-ip
~/ddns/dnspod-ddns-demo --dry-run
sudo ~/ddns/dnspod-ddns-run.sh --verbose
```

## EdgeOS scheduler

```text
configure
set system task-scheduler task dnspod-ddns interval 5m
set system task-scheduler task dnspod-ddns executable path /home/USER/ddns/dnspod-ddns-run.sh
commit
save
exit
```

Normal five-minute checks do not write the state file. A persistent write only
occurs after an address change or a successful 24-hour refresh.

## Credits

gpt-5.6-sol
