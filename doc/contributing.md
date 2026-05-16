# Contributing

## Change Submission

To submit code changes to mutter, follow the
[Change Submission section of the GNOME Project Handbook](https://handbook.gnome.org/development/change-submission.html).

Follow the mutter [coding style conventions](./coding-style.md) and the mutter
[git conventions](./git-conventions.md).

## Merge Requests

We require merge requests (MRs) to be reviewed and approved before they can get
merged.
[GNOME development freezes](https://handbook.gnome.org/release-planning/freezes.html)
do apply and restrict which MRs can be merged at any given time.

Merge requests usually target the main branch of mutter but can also target the
stable branches (see the Backports section below).

Reviewing, approving, and merging is done via the GNOME GitLab instance. Merging
is not done via the GitLab UI but by assigning the MR to the user `Marge Bot`.
There are exceptions to this rule:

* Backports, see the section below.
* When releasing, it might be a bit safer to not use Marge and instead rebase
  manually.
* In specific situations where marge already modified the commit message and
  assigning to marge again is going to cause a huge delay. Usually, assigning
  to marge again is the right action.

## Releases

Some time after a release, main gets branched into a new stable branch called
`gnome-$RELEASE` (e.g. if the main branch targets GNOME 48, the most recent
stable branch will be `gnome-47`). In the period between release and branching,
commits to main will become part of the next minor release (e.g. `48.1`). After
branching, commits to main will become part of the next major release
(e.g. `49.0`).

Releases are signed tags where the tag name is the version number (e.g. `48.3`).
The releases are taken from either the main or stable branches.

## Backports

Backports are code changes to existing releases. Usually the changes should
first get merged into main via the process described above. If such a change
makes sense to backport, the label ~"2. Needs Backport" should be applied. The
actual code changes use the process described above with a few notable
differences:

 * The MR must target the stable branch of the release it should be backported
   to (e.g. `gnome-48`)
 * Merging is done through the GitLab UI (or pushing to the branch) instead of
   assigning `Marge Bot`
