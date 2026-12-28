# Launch catalog

- `CLaunchConfigurationCatalog` validates a bounded set of configurations and
  compounds from one resolved Launch artifact. Preserve opaque adapter fields.
  Variable resolution and execution belong to [the runtime](../CLAUDE.md).
- Reject duplicate names, invalid schema, unresolved or duplicate references,
  capacity failures and stale generations or revisions without partial changes.
  Resolve compounds within the accepted folder snapshot. Never pick the first root.
- Only explicit `Clear` removes a missing source. Preserve last-good data on
  corruption. Stop rejects later Apply and Clear. Test with `LaunchConfigurationCatalog.*`.
