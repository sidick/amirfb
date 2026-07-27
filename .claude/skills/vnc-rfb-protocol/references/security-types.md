# Security types — authentication and encryption

Every publicly documented scheme, with wire format and an honest assessment of what it
actually protects against. Numbers are in `registries.md`.

**Short version for anyone choosing:** use **VeNCrypt X509Plain/X509Vnc** or the
**RSA-AES (RA2) family**. Everything else is either unencrypted, cryptographically
broken, or both.

## Contents

- [None (1)](#none-1)
- [VNC Authentication (2)](#vnc-authentication-2)
- [Tight (16)](#tight-16)
- [TLS (18)](#tls-18)
- [VeNCrypt (19)](#vencrypt-19)
- [SASL (20)](#sasl-20)
- [RSA-AES family (5, 6, 13, 129, 130, 133)](#rsa-aes-family-5-6-13-129-130-133)
- [xvp Authentication (22)](#xvp-authentication-22)
- [Diffie-Hellman / Apple ARD (30)](#diffie-hellman--apple-ard-30)
- [MSLogonII (113)](#mslogonii-113)
- [Ultra (17) and MD5 hash (21)](#ultra-17-and-md5-hash-21)
- [Security summary table](#security-summary-table)

## None (1)

No authentication. Proceed to `SecurityResult` — except on 3.3 and 3.7, where
`SecurityResult` is skipped entirely and initialisation begins immediately.

Legitimate when the transport is already secured (SSH tunnel, VPN, TLS proxy, or a
loopback-only listener). Not otherwise.

## VNC Authentication (2)

The classic challenge-response. Server sends 16 random bytes; client DES-encrypts them
with the password as key and returns 16 bytes.

| Bytes | Direction | Field |
|---|---|---|
| 16 | S→C | challenge |
| 16 | C→S | response |

**Three quirks, all load-bearing:**

1. **The password is truncated to 8 characters**, or null-padded on the right to 8. Bytes
   beyond the eighth are silently discarded — "hunter2hunter2" and "hunter2h" are the
   same password.
2. **The DES key bit order is reversed** relative to every standard DES implementation.
   Each key byte's bits must be mirrored (`0b10110000` becomes `0b00001101`) before
   being handed to a normal DES library. This is the single most common reason a
   hand-written implementation fails against real servers.
3. The challenge is encrypted as **two independent ECB blocks** — there is no chaining.

Security: broken. 56-bit DES with an effectively 8-character key, no forward secrecy,
and the rest of the session in clear. Offline cracking of a captured challenge-response
pair is trivial. Treat it as a formality, not protection, and never as the only layer on
an untrusted network.

## Tight (16)

Not an authentication scheme — a **negotiation framework** under the TightVNC project's
control. It provides tunnelling, then authentication, then a server capability list.

Flow: the server offers a list of tunnel capabilities; the client picks one (or the
server sends a zero count, meaning no tunnelling). Then the server offers authentication
capabilities and the client picks one. Capabilities are identified by a 16-byte record —
a `U32` code, a 4-byte vendor signature, and an 8-byte name.

`Tight Unix Login Authentication` is the notable sub-type: plaintext username and
password lengths followed by the strings. Safe only inside a tunnel.

After authentication, Tight also extends `ServerInit` with server capability lists
(supported message types, encodings). Clients that don't expect this will
desynchronise — if you implement security type 16, you must implement the extended
`ServerInit` too.

Vendor codes are registered with the TightVNC project, not IANA.

## TLS (18)

Anonymous-TLS wrapping, predating VeNCrypt. The server signals TLS, the handshake runs
with an anonymous certificate, and the RFB stream continues inside it — usually followed
by a nested security type for authentication.

Anonymous TLS means **no server identity verification**, so it stops passive
eavesdropping but not an active man-in-the-middle. Superseded by VeNCrypt, which handles
the same case more explicitly and adds X509. Still seen in older GTK-VNC and vino.

## VeNCrypt (19)

The most widely deployed way to get real encryption into RFB. It is a sub-negotiation:
after selecting 19, the server sends a version, then a list of subtypes; the client picks
one.

```
S→C  U8 major, U8 minor        (version, currently 0.2)
C→S  U8 major, U8 minor        (version the client will use)
S→C  U8 ack                    (0 = OK, non-zero = failure)
S→C  U8 count, U32[count]      (subtypes)
C→S  U32                       (chosen subtype)
S→C  U8 ack                    (TLS/X509 subtypes only; 1 = proceed)
```

The subtype list is in `registries.md`. The naming is systematic:

- **prefix** — `TLS` means anonymous certificate, `X509` means a real verifiable
  certificate, no prefix means no encryption.
- **suffix** — `None` (no auth), `Vnc` (VNC Auth inside the tunnel), `Plain`
  (username + password), `Ident` (identity string, no password), `SASL`.

For TLS and X509 subtypes the TLS handshake runs immediately after the ack, and
everything afterwards — including the inner authentication and all RFB traffic — is
inside the tunnel.

`Plain` sends a `U32` username length, `U32` password length, then both strings, in
clear. It is only meaningful wrapped in TLS or X509 — `Plain` on its own transmits the
password in plaintext and should never be offered.

**Only the `X509*` subtypes give you authenticated encryption.** `TLS*` subtypes use
anonymous certificates and are man-in-the-middleable. This distinction is invisible to
most users, who see only "encrypted".

## SASL (20)

Delegates authentication to Cyrus SASL, giving GSSAPI/Kerberos, DIGEST-MD5, SCRAM and so
on. Also available as a VeNCrypt subtype (263, 264).

Flow: server sends its mechanism list; client picks one and sends an optional initial
response; then a step-wise exchange until both sides report completion, each step being
a length-prefixed blob plus a continuation flag. Some mechanisms negotiate an SSF
(security strength factor) and provide their own encryption layer for subsequent data —
if so, all following RFB traffic is wrapped in SASL encode/decode calls.

Message-level detail is in `source/rfbproto.rst` under *SASL*; the exchange is
mechanism-driven and not worth paraphrasing.

## RSA-AES family (5, 6, 13, 129, 130, 133)

TigerVNC's modern scheme, and the best option when TLS certificate management is
impractical. Six variants:

| No. | Name | Key/hash | Scope of encryption |
|---|---|---|---|
| 5 | RA2 | AES-128, SHA-1 | whole session |
| 6 | RA2ne | AES-128, SHA-1 | handshake only |
| 13 | RA2r | AES-128, SHA-1 | whole session, re-keyed |
| 129 | RA2_256 | AES-256, SHA-256 | whole session |
| 130 | RA2ne_256 | AES-256, SHA-256 | handshake only |
| 133 | RA2r_256 | AES-256, SHA-256 | whole session, re-keyed |

Flow:

1. Server sends its RSA public key — `U32` bit length, then modulus and public exponent
   as big-endian unsigned integers, each `ceil(length/8)` bytes.
2. Client verifies the key (fingerprint check — this is where trust actually lives) and
   sends its own public key, which may be a different length.
3. Server generates a 16-byte random, encrypts it with the client's public key using
   EME-PKCS1-v1_5 padding, and sends it. Client does the same in reverse.
4. Session keys are derived by hashing the two randoms in opposite orders, so each
   direction has its own key:
   ```
   ClientSessionKey = SHA(ServerRandom || ClientRandom)
   ServerSessionKey = SHA(ClientRandom || ServerRandom)
   ```
   SHA-1 for the 128-bit variants, SHA-256 for the 256-bit ones.
5. Both sides exchange hashes binding the two public keys, so a substituted key is
   detected.
6. Credentials (username and password, each length-prefixed, UTF-8) are sent encrypted.
   Subtype 2 means password-only, with the username length set to 0.
7. `SecurityResult` follows, encrypted.

AES-EAX provides authenticated encryption with a 16-byte MAC and a message index that
prevents replay. The `ne` variants stop encrypting after the handshake — they
authenticate but leave the session in clear, which is a deliberate performance trade and
should be chosen consciously. The `r` variants add a second key-derivation round after
credentials, using AES-EAX rather than RSA for the new randoms, and reset the message
index.

The RA2 layer sits between TCP and RFB like TLS does; RA2 message boundaries have nothing
to do with RFB message boundaries.

**The security rests entirely on the client verifying the server's public key.** Accepting
an unknown key blindly reduces this to unauthenticated encryption.

## xvp Authentication (22)

For Xen VNC Proxy. Sends a username, target VM name and password, then continues as VNC
Authentication. Inherits every VNC Auth weakness — it is an addressing mechanism, not a
security improvement. Pairs with the xvp pseudo-encoding and messages for VM
shutdown/reboot/reset.

## Diffie-Hellman / Apple ARD (30)

Apple Remote Desktop's scheme, and the only way to authenticate against macOS Screen
Sharing.

```
S→C  U16 generator, U16 key-size, U8[key-size] prime-modulus, U8[key-size] public-value
C→S  U8[128] encrypted-credentials, U8[key-size] client-public-value
```

The shared secret is derived by ordinary DH; the AES key is the **MD5 digest of the
shared secret**. Username and password are each UTF-8, NUL-terminated, random-padded to
64 bytes, concatenated to 128 bytes, and encrypted with **AES-128 in ECB mode**.

Security: better than VNC Auth — the password is not recoverable from a passive capture,
and long passwords survive. But unauthenticated DH is trivially man-in-the-middleable,
ECB is a poor mode choice, MD5 as a KDF is not one, and the key size is whatever the
server picks. Apple typically uses 512-bit DH, which is well within reach of a determined
attacker. Protects against casual eavesdropping only; the session itself is not
encrypted.

Security types 31–35 are also Apple's and are not publicly documented.

## MSLogonII (113)

UltraVNC's Windows-credential scheme. DH with **a fixed 64-bit key size** — the community
specification states plainly that this is crackable immediately by modern hardware.

```
S→C  U8[8] generator, U8[8] modulus, U8[8] public-value
C→S  U8[8] client-public-value, U8[256] encrypted-username, U8[64] encrypted-password
```

Username and password are UTF-8, NUL-terminated, random-padded to 256 and 64 bytes, and
DES-CBC encrypted with the shared secret as both key and IV — using **the same
bit-reversed DES as VNC Authentication**.

Security: broken. A 64-bit DH modulus is not a meaningful barrier. Implement for
interoperability with UltraVNC if you must; do not present it as protection.

The original MSLogon (not II) is not publicly documented.

## Ultra (17) and MD5 hash (21)

Registered but not publicly specified. Ultra is UltraVNC's own scheme; type 21 is an MD5
hash authentication whose details were never published. Neither has a reliable public
reverse-engineering to work from, so they are out of scope here — if you need them,
read the implementation rather than guessing.

## Security summary table

| Type | Password safe from capture? | Session encrypted? | MITM-resistant? | Verdict |
|---|---|---|---|---|
| None (1) | n/a | no | no | Only inside a secure tunnel |
| VNC Auth (2) | no | no | no | Broken; formality only |
| Tight (16) | depends on sub-type | no | no | Framework, not security |
| TLS (18) | yes | yes | **no** | Passive protection only |
| VeNCrypt `TLS*` | yes | yes | **no** | Passive protection only |
| VeNCrypt `X509*` | yes | yes | **yes** | **Recommended** |
| SASL (20) | mechanism-dependent | mechanism-dependent | mechanism-dependent | Good with GSSAPI |
| RA2 / RA2_256 | yes | yes | yes, if key verified | **Recommended** |
| RA2ne variants | yes | **no** | yes, if key verified | Deliberate trade-off |
| xvp (22) | no | no | no | Broken (VNC Auth inside) |
| DH / ARD (30) | yes | no | no | Weak; Apple interop only |
| MSLogonII (113) | no | no | no | Broken; UltraVNC interop only |

Two implementation rules worth stating explicitly:

- **A server must not offer a weak type alongside a strong one and let the client
  choose** unless downgrade is intended — an active attacker rewrites the offered list.
  Where the threat model matters, offer only what you are willing to accept.
- **Rate-limit and log authentication failures.** RFB has no built-in throttle, and the
  deprecated "too many attempts" status is not a substitute.
