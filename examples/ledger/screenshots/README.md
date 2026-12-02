# Ledger screenshots

Four 1180 × 860 captures of the dashboard, one per page:

| File | Page |
| --- | --- |
| `overview.png` | KPI cards, trial balance, recent entries and the balance sheet |
| `journal.png` | every posted entry |
| `accounts.png` | the chart of accounts with balances |
| `reports.png` | the trial balance, income statement and balance sheet reports |

The images are drawn by the same `std.ui` display list the window consumes, so
they do not depend on the platform's widget toolkit. The layout is
deterministic; the only platform-specific part is the font the Skia backend
loads.
