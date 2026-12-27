# LAN Protocol

UDP port 48123 is the discovery port.

## Discovery request

`WICAM1|type=DISCOVER|sender=<sender-id>`

## Discovery response

`WICAM1|type=PRESENT|name=<name>|id=<uuid>|address=<ipv4>`

Receiver responses are validated for UUID format and bounded field lengths. The discovery channel is not a media endpoint.

## Pairing

Pairing will use a short human-approved code plus an ephemeral nonce and a cryptographically keyed pairing approval. The pairing code is never used as the WebRTC SRTP key. DTLS/SRTP remain the media security boundary.

## Signaling and pairing

Versioned `WICAM2` messages use TCP port 48124 with a 4-byte network-order length and bounded UTF-8 text payload. Supported types are `PAIR_REQUEST`, `PAIR_ACCEPT`, `PAIR_REJECT`, `SDP_OFFER`, `SDP_ANSWER`, `ICE_CANDIDATE`, and `SIGNAL_ERROR`.

Pairing uses a six-digit human-approved code, an ephemeral nonce, and HMAC-SHA256 proofs. UDP discovery is never treated as authentication. The code is not used as the SRTP key; libdatachannel DTLS/SRTP remains the media security boundary. Session proofs bind the pairing proof, session ID, and nonce.

SDP and ICE are exchanged only after an approved pairing session. Signaling includes bounded payload validation and rejects unsupported protocol versions.
