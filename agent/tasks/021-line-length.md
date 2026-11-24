# 021. Bring source lines within the 150-character limit

Status: Open

## Outcome and scope

Apply the 150-character limit to existing first-party C++ and HLSL sources and
headers. Exclude generated files, build outputs, and third-party code.

## Acceptance criteria

- Inventory lines longer than 150 characters, including indentation and comments.
- Wrap declarations, calls, conditions, comments, and literals without changing
  runtime behavior or literal values. Preserve CRLF and existing indentation.
- Group formatting changes into focused commits by module.
- Review existing continuations as well. Join declarations and expressions that
  fit on a single line and have no separate formatting rule.
- Repeat the inventory and verify that the in-scope files satisfy the limit.
- Build the affected C++ targets and compile affected HLSL entry points.
