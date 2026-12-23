<!-- SPDX-License-Identifier: MPL-2.0 -->

# Independent fork, licensing and contribution boundaries

This repository is an independent, AI-assisted experimental fork of
[EmberEmu/Ember](https://github.com/EmberEmu/Ember). The upstream project,
its maintainers, and Blizzard are not represented by this fork; no
endorsement or affiliation is claimed. Its lab branches are for isolated
server architecture research. Upstream code and attribution remain
under the original licensing terms. The upstream `development` mirror
is not changed by lab work.

## Ember source and notices

- The original [MPL 2.0 license](https://github.com/EmberEmu/Ember/blob/development/LICENSE)
  remains intact. Modified MPL-covered source files are distributed under
  MPL 2.0. New, original lab software and documentation use MPL 2.0 as well.
  Preserve every existing copyright, license, patent, disclaimer and
  liability notice; add accurate license metadata without claiming
  authorship on behalf of the upstream maintainers.
- The public lab branch/commit is the available source form for its
  corresponding build. If someone later distributes a binary, container
  image, or release, provide recipients a source link pinned to the exact
  corresponding commit, include the MPL notice/license, preserve
  third-party notices, and review all dependency licenses. No public
  binary distribution or packaged game client is part of the lab.
- MPL 2.0 does not grant trademark or logo rights. Keep upstream
  acknowledgments, but call the derivative an unofficial fork and do not
  brand derivative releases as official Ember or Blizzard products. Do not
  create new derivative branding from the upstream or game logos.

The license text governs. See the
[license steward's FAQ](https://www.mozilla.org/en-US/MPL/2.0/FAQ/)
for file-level source distribution and notice guidance.

## Upstream contribution rules

Read the [upstream README](https://github.com/EmberEmu/Ember/blob/development/README.md#-llm-contributions-policy)
and [style guide](https://github.com/EmberEmu/Ember/blob/development/docs/Coding%20Style%20Guide.md)
before considering upstream contributions. Upstream's README explicitly
prioritizes human engineering, allows limited LLM-assisted contributions
subject to review, and rejects large AI-generated feature implementations.
Accordingly, all AI-assisted subsystem experiments remain within this
independent fork. Do not open upstream PRs, make upstream support requests
or present this work as accepted by its maintainers. Any future upstream
submission would require the fork owner to approve it, meet the then-current
policy, disclose assistance accurately, and keep the scope independently
reviewable.

## Other projects and game assets

Ember follows an independently implemented architecture. Other open-source
emulators may provide protocol research and design references, but their
licenses do not automatically match MPL 2.0. Keep source provenance clear,
link reference material, and do not copy code or content from another core,
leaked source or proprietary project without a separate compatible-license
review. Preserve all existing dependency notices and review any newly
introduced dependency before distributing it.

The MPL covers Ember's source, not World of Warcraft clients, art, music,
game data, trademarks, accounts, or Blizzard services. Never commit,
upload, distribute or bundle proprietary game assets or real credentials.
Synthetic data and independently implemented server-side fixtures are
the default research/test inputs. No connection to official services,
interference with other users, public realm hosting, commercialization,
or changes that bypass the upstream client integrity or authentication
checks are in scope.

Blizzard's [published EULA](https://www.blizzard.com/en-us/legal/2c72a35c-bf1b-4ae6-99ec-80624e1b429c/blizzard-end-user-license-agreement)
separately restricts protocol emulation and unauthorized server
connections. A research purpose, offline environment, or owning original
media does not by itself establish an exception or permission. Any actual
proprietary-client usage requires the applicable license terms or other
lawful authorization to be assessed separately. No legal conclusion is
made by this document.

## Review gate

Before a lab PR is published, verify:

1. Original license and notices remain; new original files have MPL 2.0
   notices and the source is available at the exact tested revision.
2. The fork is clearly identified, no proprietary assets, credentials,
   imported incompatible code, or unreviewed dependency are included.
3. CI runs remain read-only/isolated; no distribution or upstream PR is
   implied by testing the source.
4. For any future executable distribution, check exact source availability,
   license notices, dependency terms, and branding before release.

Audit scope (2026-12-23): the development baseline
`03840a86e4422076b6097fc9245198e98ba6baad` and verified M2 tree at
`b6435e039cd4d2f15f1dfaf6d61fc0acff3f8dfa`. The original LICENSE blob
was identical, the change list contained 88 text/source/config/test/doc
files, no new client binaries or asset files, and all available upstream
top-of-file notices on the 47 modified files were preserved. This is a
source review, not exhaustive legal clearance or verification of rights
to a proprietary client.
