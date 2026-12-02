# Security review

A review of the finished code (December 2026) against the threat model in
[todo.md](todo.md): clients are trusted and on a private network; template
and data content is untrusted and must not exhaust memory, CPU or disk, or
reach files, network or environment. The safety of rendered HTML is out of
scope.

Each area lists what was checked, and the findings with how they were fixed.
Every fix has a test.

## Parser and interpreter

Checked:

- Template bytes must be valid UTF-8, and the parser's nesting limit bounds
  every recursion: blocks, subexpressions, and the interpreter that walks them
  (`Stack.*` tests measure each level against its stack allowance).
  `load_config` refuses limits too large for the main thread's stack.
- JSON nesting is limited by the envelope scanner, before any document is
  built. Only the four known envelope members are ever built, and `data` is
  measured as sent. yyjson parses without recursion, and printing a value
  (arrays flatten) is iterative too.
- Paths reach only the data: objects, array indexes and `.length`. There is no
  route to files, environment, or prototype-like members.
- Every evaluated node and output chunk costs a step. Work proportional to a
  string's length (comparisons, `length`, `formatDate`) advances the clock
  check, so a long string cannot delay the deadline much. Output and helper
  results are each capped at the output limit, and the length is checked
  before appending.
- `formatDate` guards against out-of-range dates and overflow, and the parser,
  renderer and `formatDate` have libFuzzer targets under ASan + UBSan.
- Errors carry a position, and a parse error may quote a name from the
  template: they go only to the client that sent it, and are never logged.

No findings.

## Cache paths

Checked:

- A hash reaches a path only after `valid_template_hash` (exactly 64 lowercase
  hex characters), both from requests and in the cache itself. Names are
  relative to a directory descriptor (`openat` and friends), opened with
  `O_NOFOLLOW`, so a symlinked subdirectory or file is refused.
- The startup wipe deletes only regular files whose names are ours, checked
  with `fstatat(AT_SYMLINK_NOFOLLOW)`.
- The exclusive `flock` keeps two processes off one directory.
- A file's size is taken from the index, never from the file, and a file of
  any other length is a miss.

Findings:

1. **A non-regular file could block the event loop.** `lookup` opened the
   cache file with a blocking `open`, and a FIFO in its place would hang the
   server. It now opens with `O_NONBLOCK` and reads only a regular file
   (`ANonRegularFileIsAMissWithoutBlocking`).
2. **Inserting could write through a hard link.** The temporary file was
   opened with `O_TRUNC`, which truncates and overwrites whatever file a hard
   link of that name points to. It is now unlinked first and created with
   `O_EXCL` (`InsertNeverWritesThroughALinkedTemporaryFile`).
3. **An existing subdirectory kept its permissions.** A subdirectory made by
   someone else might be readable or writable by other users. It is now set
   to `0700` at startup (`RestrictsTheSubdirectoryToItsOwner`).

Findings 1 and 2 need write access to the cache directory, which an attacker
under this threat model does not have. They are fixed as defence in depth.
Templates read from the cache are not rehashed: anyone who can write there
can already change what renders.

## Authentication and TLS

Checked:

- `key` mode: the scheme is matched case-insensitively, the key hashed with
  SHA-256 whatever it is, and compared against every configured key with
  `CRYPTO_memcmp`, so the time taken shows neither validity nor which key
  matched. The keys file is wiped from memory after loading, and keys are
  never logged.
- `client-cert` mode: a render is allowed only when the `SSL` handle has a
  peer certificate **and** `SSL_get_verify_result` is `X509_V_OK`. uSockets
  sets `SSL_VERIFY_PEER` with no verify callback, so a certificate that fails
  verification fails the handshake. The client purpose is checked by OpenSSL.
- Authorization is decided from headers and the TLS session alone, before any
  of the body is read, and a refused request closes its connection.
- Session resumption is off (no cache, no tickets), so certificate checks
  cannot be skipped by resuming.
- `key` and `client-cert` refuse to start without TLS. Encrypted private keys
  are refused instead of prompting for a passphrase.
- uWebSockets rejects requests with both `Content-Length` and
  `Transfer-Encoding`, or conflicting `Content-Length` values, so the framing
  cannot be smuggled. Headers are capped at 4 KiB and 100 fields.

Findings:

4. **TLS 1.2 used OpenSSL's default cipher list.** uSockets sets ciphers only
   when given DH parameters, so TLS 1.2 also offered CBC suites and RSA key
   exchange without forward secrecy. TLS 1.2 now offers only ECDHE with
   AES-GCM or ChaCha20-Poly1305, in the server's order
   (`OffersTls12OnlyForwardSecretAeadCiphers`).
5. **Renegotiation was off only by OpenSSL's default.** OpenSSL 3 refuses
   client-initiated renegotiation by default. It is now refused explicitly
   with `SSL_OP_NO_RENEGOTIATION`, along with compression, so the
   certificate checked before a body cannot change under it
   (`RefusesRenegotiation`).

## Limits

Checked:

- The body cap is enforced from `Content-Length` before reading, and by
  counting bytes as they arrive, chunked or not. Request bodies and unsent
  responses are reserved against their totals, released on every path
  (`Load.ReleasesEverythingWhenClientsAbortAtEveryStage`).
- A total receive deadline backs up uWebSockets' resettable idle timeout. The
  connection cap closes connections as they are accepted.
- One deadline covers parsing and rendering. The step budget and output cap
  are deterministic. Allocation failure fails only its request.

Findings:

6. **Other paths read and discarded bodies with no bound.** A request to any
   path but `POST /render` was answered and its connection kept open, while
   uWebSockets read and discarded whatever body followed. That body had no
   size cap and no total deadline, since only `/render` registers one, so one
   connection could stream forever at little cost. Those paths now close the
   connection after replying when the request declares a body
   (`Server.ClosesAfterAnsweringABodyOnlyRenderReads`).
