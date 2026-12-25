Updates
=======
An update is a set of static files on a web server: two JSON files per release and signatures next
to each of them. There is no service behind them and no database, nothing is stored about the
machine that asks, and publishing a release means uploading files and committing text.

This document is what to write into those files and what the applications do with them.

Layout
------
Versions grow one way whatever the channel, and a release is the same release in every channel that
offers it. So the manifests are shared, and a channel is one file with its rules. The server is
`https://aspia.org/updates`, an application reads `<server>/<channel>.json` and then
`<server>/versions/<version>.json`.

```
updates/
  stable.json
  stable.json.sig
  stable.json.signatures
  beta.json
  beta.json.sig
  beta.json.signatures
  alpha.json
  alpha.json.sig
  alpha.json.signatures
  versions/
    3.0.12.json
    3.0.12.json.sig
    3.0.12.json.signatures
```

There are three channels: `stable`, `beta` and `alpha`. A name that is not one of them is read as
the stable one, so a setting written by another version cannot send a check elsewhere. Moving a
release to another channel is a change of that channel's file; in the manifest only the channel it
names changes.

**Every channel must have its file, even when nothing is offered.** A missing file is
indistinguishable from a server that is down: the application gets a 404 and reports a failed check
instead of "no updates". The smallest file that says "nothing here":

```json
{
  "format": 1,
  "targets": {},
  "updates": []
}
```

The packages themselves are not served from this directory. A release manifest names the directory
they lie in, and that can be anywhere. A mirror is the exception and keeps them itself, see below.

**Versions up to 3.0.11 read another layout.** They looked for `<server>/<channel>/latest.json` and
`<server>/<channel>/<version>.json`, a directory per channel. That layout is removed, as no machine
runs these versions any more; they no longer find updates.

Channel rules
-------------
`<channel>.json` is read at every check. It answers one question: what is offered to the version
that is asking.

```json
{
  "format": 1,
  "targets": {
    "latest": "3.0.5"
  },
  "updates": [
    { "source": "2.6.0", "target": "3.0.0" },
    { "source": "3.0.4", "target": "@latest" },
    { "source": "3.0.5", "target": "@latest" }
  ]
}
```

- `format` is the version of the schema and is 1. A file with anything else is not read.
- `source` is an exact version, one entry per released version. There are no version masks.
- A version here has three parts. The fourth part of `3.0.5.8006` is the build number and takes no
  part in any comparison.
- `target` is a version or a label written as `@name`; the keys of `targets` are written without
  the `@`. The prefix is what makes a typo visible: a version can never begin with `@`, so a
  misspelled label cannot be mistaken for a version.
- A label is the only place where the current version is written down. A release moves the label
  and leaves the entries alone, and moving the label back withdraws a release.
- A migration barrier, where a version can only be updated through an intermediate one, is written
  as a literal version and is not moved by later releases: `2.6.0 -> 3.0.0`.

What an application makes of it:

| Case                                                 | Result                             |
| :--------------------------------------------------- | :--------------------------------- |
| No entry whose `source` is the running version       | No updates, and no further request |
| `target` names a label that `targets` does not have  | The check fails                    |
| `target` is not a version                            | The check fails                    |
| The target version is not newer than the running one | No updates                         |
| The target version is newer                          | Its manifest is read next          |

A target equal to its own version is not an error, so the entry for a release can be published
together with that release: it does nothing until the label moves on.

Release manifest
----------------
`versions/<version>.json` describes one release: what it is, where its files are and what they must
hash to. It is the same for every channel, so its description is too.

```json
{
  "format": 1,
  "version": "3.0.5",
  "channel": "beta",
  "description": "Maintenance release, no functional changes since 3.0.4.",
  "path": "https://files.aspia.net/beta/3.0.5",
  "packages": {
    "host": {
      "windows": {
        "x86_64": [
          { "format": "msi", "file": "aspia-host-3.0.5-x86_64.msi", "sha256": "d431..." }
        ],
        "x86": [
          { "format": "msi", "file": "aspia-host-3.0.5-x86.msi", "sha256": "594f..." }
        ]
      },
      "linux": {
        "x86_64": [
          { "format": "deb", "file": "aspia-host-3.0.5-x86_64.deb", "sha256": "6618..." },
          { "format": "rpm", "file": "aspia-host-3.0.5-x86_64.rpm", "sha256": "7e81..." }
        ]
      },
      "macosx": {
        "x86_64": [
          { "format": "pkg", "file": "aspia-host-3.0.5-universal.pkg", "sha256": "d5cb..." }
        ],
        "arm64": [
          { "format": "pkg", "file": "aspia-host-3.0.5-universal.pkg", "sha256": "d5cb..." }
        ]
      },
      "android": {
        "arm64": [
          { "format": "apk", "file": "aspia-host-3.0.5-arm64.apk", "sha256": "9bad..." }
        ]
      }
    },
    "client": { },
    "router": { },
    "relay": { }
  }
}
```

The names under `packages` are the ones an application works out for itself, and nothing else is
looked at:

| Level            | Values                                  |
| :--------------- | :-------------------------------------- |
| Application      | `host`, `client`, `router`, `relay`     |
| Operating system | `windows`, `linux`, `macosx`, `android` |
| Architecture     | `x86`, `x86_64`, `arm`, `arm64`         |
| Package format   | `msi`, `deb`, `rpm`, `pkg`, `apk`       |

A key that is absent is legal and means the release has no build for that combination: no update is
offered and nothing is reported as broken. That is how a platform is dropped. Since 3.0.3 the
32-bit Windows build ships the host alone, and the manifest simply has no `client` under
`windows` / `x86`.

The files of one architecture are a list because Linux has two formats and which one to install
depends on the package manager of the machine. The entry whose `format` matches what the machine
prefers is taken; if none matches, the first entry is taken, and the user may be left to install it
by hand.

An entry names a file, not an address. The files of a release lie in one directory, `path` names it
once, and moving the storage is one line to change instead of nineteen. File sizes are not
recorded: the hash covers everything a size would.

`channel` is the most stable channel the release was put into: a release put into beta is a beta
release until it is put into stable. The rules say where an installed version goes now and forget a
release once they lead past it, so this is the only place that keeps what a release is. A router
reads it to tell its administrator which channels a version was released into; the applications do
not read it.

Requirements. Anything broken here is a failed check, not "no updates":

| Field                 | Rule                                                                 |
| :-------------------- | :------------------------------------------------------------------- |
| `format`              | Is 1                                                                 |
| `version`             | A version, and the same one the rules pointed at                     |
| `channel`             | `stable`, `beta` or `alpha`; read by a router only                   |
| `description`         | One line of English, at most 4096 characters, and not translated     |
| `path`                | Not empty, without a trailing slash (an extra one is trimmed anyway) |
| `file`                | Not empty, a file name and not an address                            |
| `path` + `/` + `file` | Between 10 and 256 characters                                        |
| `sha256`              | Exactly 64 characters, lowercase hexadecimal                         |
| `format`              | Not empty, one of the formats listed above                           |

The files of a manifest, their hashes and the path are written once and are not edited afterwards.
A mistake in a release is corrected by the next release, not by rewriting what was published. What
does change is `channel`, and the description with it, when the release is put into a more stable
channel.

Signatures
----------
Every file has `<name>.signatures` next to it, and `<name>.sig` for the applications before 3.7.0.

`<name>.signatures` is JSON:

```json
{
    "format": 1,
    "signatures": [
        {
            "ed25519": "<the Ed25519 signature in base64>",
            "key": "<the SHA-256 of the public key in hex>",
            "mldsa87": "<the ML-DSA-87 signature in base64>",
            "scheme": 2
        }
    ]
}
```

A file may carry several signatures: of two keys while a key is replaced, and of two schemes when a
new one comes. It is good when one of them is made in a scheme the application knows by a key it
has. A signature of a scheme the application does not know, or of a key it does not have, is passed
over. A missing file, another `format` or more than 8 signatures mean the file is treated as absent.

`scheme` is the version of the signature scheme, not the name of an algorithm: it covers everything
that can change, the algorithms, what exactly is signed and how it is encoded. `key` names the key
a signature is made with, so a key that signs a file again replaces its own signature and leaves the
others where they are.

Scheme 2 is ML-DSA-87 and Ed25519 over the bytes of the file, each signature in its own field. It is
good only when both of them are. Its private key is the seed of ML-DSA-87 (32 bytes) followed by the
private key of Ed25519 (32 bytes), its public key is the public key of ML-DSA-87 (2592 bytes)
followed by the one of Ed25519 (32 bytes).

`<name>.sig` holds one line, `1:` and the Ed25519 signature of the file in base64:

```
1:xhTQ0HNUb8y9k5fZ8oDVTGpVJ0kHTqOaFqLkqz9F8Rk8mQeXhE6c0tIY1FZKQe7L5H1p8vF3sJmZ0rQyWm0nBw==
```

Only the applications before 3.7.0 read it, and it goes away with them.

An application checks a signature against the public keys built into it. There is room for more
than one: while a key is replaced, files carry the signatures of both keys, and the versions that
know only the old one keep reading them. No other key can be entered: a server of one's own is a
mirror and serves the files as they were signed. The versions before 3.8.0 took a key in the
settings of the client and the host, and that setting is no longer read.

```
aspia_signer genkey <private-key>               creates a key of scheme 2 and prints its public half
aspia_signer sign <private-key> <file>...       writes a signature next to each file
aspia_signer signdir <private-key> <dir>...     signs every json file under the directory
aspia_signer verify <public-key> <file>...      checks the signature of each file
aspia_signer verifydir <public-key> <dir>...    checks every json file under the directory
```

A key of scheme 2 writes and checks its signature in `<file>.signatures` and leaves the signatures
of other keys there. An Ed25519 key writes and checks `<file>.sig`.

A private key is a file. A public key is the key itself in hex or a file holding the private key it
belongs to, so the same file works for signing and for checking.

`signdir` and `verifydir` take the manifests lying under the directory, subdirectories included,
and not the signatures next to them. An Ed25519 signature is the same every time it is made, an
ML-DSA-87 one is not: a file signed again gets a new `<name>.signatures` even when it did not
change. So a release signs only the files it changed and checks the whole directory with
`verifydir`.

Signing is the last thing done to a file. A file edited after signing keeps the signature of what
it used to be, and every application will read it as missing. Before publishing, verify with the
public key, which is exactly what the applications will do.

What an application does
------------------------
First, the application finds its operating system, its architecture, and its package format. The
operating system and the architecture come from the build. The package format is `msi` on Windows
and `pkg` on macOS. On ALT Linux and SUSE, the package format is `rpm`. On other Linux systems, the
package format is `deb` if there is `apt-get`. If there is only `dnf`, the package format is `rpm`.

From version 3.9.0, the Android applications do not update themselves. The manifests of version 3.8.3
and earlier contain `apk` files for the older applications. From version 3.9.0, a manifest has no
`android` key. Thus, if a channel supplies version 3.9.0 or later, an older Android application does
not find an update.

1. Reads `<channel>.json` and its signature.
2. Finds the entry for its own version and resolves the target, a label through `targets`. Nothing
   offered ends the check here, with no further request.
3. Reads `versions/<target>.json` and its signature.
4. Takes the file for its application, system and architecture, and checks that the version inside
   the manifest is the one the rules pointed at.
5. Downloads the file into a directory only its owner can write to, and compares the hash with the
   manifest. A file that does not match is refused and nothing is started.
6. Gives the package to the installer of the operating system. On Windows, the command is
   `msiexec /i`, and it shows no window if no person monitors the installation. On macOS, the command
   is `installer -pkg`. On ALT Linux and on systems with `deb` packages, the command is
   `apt-get install -y`. On SUSE, the command is
   `zypper --non-interactive install --allow-unsigned-rpm`. On other systems with `rpm` packages, the
   command is `dnf install -y`.

What this asks of the hosting:

- Both JSON files and both signatures answer over `http` or `https` with code 200. Redirects are
  followed, up to fifteen of them.
- A JSON file is at most 1 MiB.
- The certificate of the server is verified.
- A check has 30 seconds to connect and 60 seconds in total, so the files have to be served
  quickly. The packages themselves are downloaded without such a deadline.
- A cache or CDN in front of the files holds them for minutes, so a published release is not
  visible at once.

Because the packages are installed without anyone answering questions, a package has to install
quietly, replace a running installation, and bring the service back up by itself.

When applications check
-----------------------
**Client.** Once at start, when checking is enabled in its settings, and whenever a person asks in
the settings. What is found is offered in a dialog.

**Host, asked for.** A person opens the settings of the host and asks. A host connected to a router
does not offer that.

**Host, by itself.** On Windows, when automatic updates are on, no more often than the number of
days set there. Nobody is watching: it downloads and installs quietly. A host connected to a router
does not check by itself, the router updates it as described below. An administrator of the router
can still tell a host to check now, and that check goes to the server like any other.

**Router and relay.** Only when asked from the command line: `--check-update` and
`--install-update`, with `--update-channel` naming the channel.

Mirrors
-------
The settings of the client and the host take the address of another server. Any server but
`https://aspia.org/updates` is a mirror of it. The official one is told by its host and path,
however the scheme and the port are written.

A mirror serves the same files with the same signatures, and the packages as well. An application
does not follow `path` when it reads a mirror, it takes `<server>/files/<version>/<file>`.

```
updates/
  stable.json
  stable.json.signatures
  beta.json
  beta.json.signatures
  alpha.json
  alpha.json.signatures
  versions/
    3.0.5.json
    3.0.5.json.signatures
  files/
    3.0.5/
      aspia-host-3.0.5-x86_64.msi
```

Everything is checked as if it came from the official server, so a mirror cannot publish a release
of its own: a file that is not signed by a built-in key is read as missing.

Hosts of a router
-----------------
A router updates the hosts connected to it. It keeps a mirror of its own, an administrator approves
the versions, and the hosts take them from the router instead of the server.

**The mirror.** The directory `updates` in the data directory of the router, laid out as any other
mirror. From time to time, or when an administrator asks, the router reads the rules of the
channels it takes from the official server and downloads the releases they lead to: the manifest
and every package it lists for the host, the client and the relay. A release newer than the router
itself is not taken. A release is ready when its manifest is signed and all those packages are in
place and hash to what it says, and only a ready release can be approved. The manifest of a release
the rules lead to is read again every time, because its `channel` changes when the release is put
into a more stable channel. A release that nothing needs any more is removed.

A router takes one channel and the more stable ones, the stable channel alone unless it is set
otherwise. Their rules are required: a channel whose rules are missing or do not check is not
updated, and neither are the less stable ones. The rules of the other channels are neither
downloaded nor read, whatever the directory holds, and a host of such a channel goes by the rules
of the nearest channel the router takes.

A router can be set to download nothing, and then it removes nothing either. An administrator
copies the files into the directory, and they are checked the same way. That takes the rules of
every channel the router takes and the release of every version they lead to, a migration barrier
included, see the approval below.

**Approval.** Every host has a channel on the router: the stable one unless an administrator sets
another, or none at all, which leaves the host without automatic updates. A version is approved for
a channel and with it for the less stable ones, so for stable that is every host and for alpha the
alpha hosts alone. It can be approved for a channel when it was released into that channel or a
more stable one, which is what `channel` of its manifest says, when it and every older version the
rules of the channel lead to are ready, and when it has no approval for the channel. The rules do
not have to lead to the version itself: a release they have gone past can still be approved while
the router has it. A version can get the approval again after an administrator removed the approval.

A host gets the newest approved version of its channel. The rules of the channel give the newest
version that a host can get. Some hosts must install other versions before the approved version.
These versions get the approval for the same channels at the same time. The router does not change
an approval, and the router does not remove an approval.

An administrator can remove the approval of a version for a channel and for the more stable
channels. The approvals of the other versions do not change. The hosts that have this version keep
it.

**Delivery.** The router tells a host which version to take, a few hosts at a time. The host
connects to the update port of the router at the address it reaches the router by, and asks for the
manifest and the package for its system. It checks them as it checks a server: the signature
against the built-in keys, the version, which must be the one named and newer than its own, and the
hash of the package. Then the package is installed as usual. So a router that is taken over can
neither hand out a build of its own nor roll a host back.

An Android host is not updated this way. A host older than 3.8.0 reads the command as "check now"
and goes to the server itself.

Example
-------
A Windows host of version 3.0.4.8006 on the beta channel, against the files above:

1. `https://aspia.org/updates/beta.json` and its signature are read, and the signature is good.
2. The running version is 3.0.4, the entry `{ "source": "3.0.4", "target": "@latest" }` matches,
   the label `latest` resolves to 3.0.5, which is newer.
3. `https://aspia.org/updates/versions/3.0.5.json` and its signature are read.
4. Under `packages.host.windows.x86_64` there is one entry, an `msi`, which is what Windows wants.
5. The file is `https://files.aspia.net/beta/3.0.5/aspia-host-3.0.5-x86_64.msi` and must hash to
   what the entry says.
6. The package is installed quietly. It stops the service, replaces the files and starts it again.

The same host on Linux would take the `rpm` entry where `dnf` is the manager and the `deb` entry
where `apt-get` is. A client on 32-bit Windows would find nothing under
`packages.client.windows.x86` and would be told there is no update.

Publishing a release
--------------------
1. Upload the files of the release to the directory `path` will name. The hashes go into the
   manifest from exactly those files: a release rebuilt with another build number hashes
   differently, and the installation then stops on a package that does not match the manifest.
2. Add `versions/<version>.json`, with `channel` naming the channel the release is put into. For a
   release that is already published and now goes into a more stable channel, change `channel` and
   the description in its manifest instead.
3. In the file of every channel that offers the release, move `targets.latest` to the new version
   and add an entry for the version that came before it. A less stable channel is never behind a
   more stable one: a release put into beta goes into alpha as well.
4. Sign every file that changed with both keys, the one of scheme 2 and the Ed25519 one, and verify
   all of them with both public keys.
5. Commit everything in one go. There is no intermediate state to be caught in.

Nothing else in the files is touched. The installers of versions that entries still lead to,
intermediate ones included, stay where they are.

Withdrawing a version
---------------------
Removing the entry whose `source` is that version ends support for it: machines running it are told
there is nothing, and they stay where they are until someone installs a new version by hand.
A version withdrawn for good loses its manifest and its signature files as well, and then nothing
leads into it or out of it.

A release that should no longer be installed is taken back by moving the label to the previous
version. The manifest and the packages can stay: without a rule leading to it, nothing reads them.
