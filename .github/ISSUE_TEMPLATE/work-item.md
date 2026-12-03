---
name: Work item
about: Track one capability, its acceptance criteria, dependencies and trial evidence.
title: ''
labels: ''
assignees: ''
---

## Scope and ownership

- Capability and limits:
- Owner (assign this issue):
- Dependencies (link issues or PRs; write `none` if independent):
- Actual base and intended merge target:
- Draft implementation PR:

## Acceptance

- [ ] State an observable result and the check that distinguishes success from failure.

## Trial record

- Project-wide run-tracking issue and reserved run ID (write `unreserved` until allocated there):
- Revision evaluated:
- Docs-only trial PR to `main` and published `journal/trials/NNN.md` path (required even for a hold or non-run):
- Hosted CI result and scope:
- Reviewed VM result and evidence, or reason not run:
- Integration decision and blocker, if any:
- Rollback and affected dependencies:

## Disposition

Link competing or duplicate issues and identify the canonical issue. Record which acceptance criteria were met or remain open. A journal PR references this issue without closing it; publication alone does not establish acceptance.

### Next task

- Successor issue and the diagram requirement or boot gate it advances:
- Responsible owner and lane (host only, bench A or bench B):
- Ready now, or blocked until this specific observation:
- Check and evidence that will establish progress:

Link the actual queued work, not just an intention. For the last task of a milestone, link its accepted evidence and the next unmet milestone, or the evidence that the entire diagram is complete. See [the closeout rules](https://github.com/kuro1337WStuff/hv/blob/main/journal/project-workflow.md#merge-and-close).
