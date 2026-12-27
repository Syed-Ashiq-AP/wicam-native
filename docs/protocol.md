# LAN Protocol

UDP port 48123 is the discovery port.

## Discovery request

`WICAM1|type=DISCOVER|sender=<sender-id>`

## Discovery response

`WICAM1|type=PRESENT|name=<name>|id=<uuid>|address=<ipv4>`

Receiver responses are validated for UUID format and bounded field lengths. The discovery channel is not a media endpoint.

## Signaling and pairing

Versioned `WICAM2` messages use TCP port 48124 with a 4-byte network-order length and bounded UTF-8 text payload. Supported types are `PAIR_REQUEST`, `PAIR_ACCEPT`, `PAIR_REJECT`, `SDP_OFFER`, `SDP_ANSWER`, `ICE_CANDIDATE`, and `SIGNAL_ERROR`.

The receiver demo reads its six-digit shared code from `WICAM_PAIRING_CODE`; it does not prompt for human approval. The code is currently included in the TCP `PAIR_REQUEST` in cleartext, so anyone able to observe LAN signaling can learn it. The HMAC response proof authenticates the response to the sender but does not hide the code or provide resistance to offline guessing. This is a low-assurance LAN pairing mechanism, not a secure password exchange. Use a trusted private LAN and do not expose either port publicly.

The receiver limits a signaling connection to five pairing attempts per 60-second window, rejects repeated nonces on that connection, and expires accepted sessions after ten minutes. These controls limit online replay and brute force but do not prevent a passive observer from recovering the code. The code is not the SRTP key. After WebRTC negotiation, libdatachannel DTLS-SRTP protects media. TCP signaling itself is not encrypted.

The receiver validates session IDs and expiry on incoming SDP offers and ICE candidates. Signaling includes bounded payload validation and rejects unsupported protocol versions.

### Security status and TLS migration

- `PAIR_REQUEST` is not cryptographically authenticated at the message layer: it carries the six-digit code in plaintext. The receiver compares it with `WICAM_PAIRING_CODE`.
- `PAIR_ACCEPT` has an HMAC-SHA256 proof over the pairing proof, nonce, and session ID. The Windows CLI and Linux demo sender check that response proof and its nonce/peer IDs. This does not provide confidentiality or protect the request code from passive capture.
- `SDP_OFFER`, `SDP_ANSWER`, and `ICE_CANDIDATE` are plaintext TCP messages. Offers and incoming receiver candidates are checked against the active session ID, but messages do not each carry an authenticated MAC. The session ID is a bearer credential visible on the wire.
- Pairing attempts are limited to five per 60-second policy window for the single accepted signaling connection. Request nonces are remembered on that connection. Receiver signaling sessions expire after ten minutes. These are online controls, not protection against offline guessing or interception.
- WebRTC media uses DTLS-SRTP after negotiation. This protects media packets; it does not encrypt or authenticate the TCP signaling exchange or establish a verified application identity for the peer.

A compatible future design should add a versioned TLS 1.3 signaling transport (Schannel on Windows and a supported TLS backend on Linux) with explicit certificate identity verification. Pairing should approve and pin a receiver certificate fingerprint, and the sender should verify that fingerprint on reconnect. Do not silently fall back to plaintext. A migration should introduce a new protocol/port capability, keep the current plaintext path explicitly marked legacy during a bounded transition, and remove it only after both sender and receiver releases support TLS. This proposal is not implemented.
