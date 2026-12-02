# Publishing a clean source snapshot

A cleaned working tree does not remove old content from existing Git history. Keep the
development repository and export a source snapshot to seed a new public repository.
Do not copy its `.git` directory, push its old branches/tags, or merge its private history
into the public repository.

First prepare a reviewed source tree: exclude personal designs, project-derived
datasets, local configuration, development journals and private screenshots. A
text scan cannot identify private geometry or unlabelled project data. Review
images and compressed fixtures as well as source, and keep the exact inclusion
manifest and exclusion report outside the public repository.

From that reviewed checkout, run:

```sh
python scripts/export_public.py --output build/public-source --forbid INTERNAL_NAME
```

Replace `INTERNAL_NAME` with the private identifier to exclude; repeat `--forbid` for
additional names. The exporter includes tracked files and non-ignored new files from the
current working tree; it does not decide which files are suitable for publication.
It rejects forbidden text in file names and bytes, symlinks, and an
existing destination. Git metadata, ignored builds, local settings and caches are omitted.
`.public-source.json` records SHA-256 hashes for every copied source file. Review the
export and check that the desired local changes are included before publishing.

Initialize the public repository inside the exported folder, configure its intended
remote, and commit that source as its first release. Run the platform build and MCP checks
from the exported tree before publishing desktop binaries. The GPL license and attribution
notices are included. Source and binary releases should identify the same public revision.

For later releases, export to another new directory, then apply that snapshot to the public
checkout and review additions, changes and deletions. Keep the public checkout's own `.git`
directory. Commit the source update on its public history; do not merge private commits.
The export check should pass every time, including for newly added documentation and tests.
