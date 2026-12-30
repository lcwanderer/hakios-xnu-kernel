<!-- SPDX-License-Identifier: MIT -->
# Source and license notes

The portable helpers are HakiOS project source. The selected wireless
implementation is v255 from the Venice v520 build. The table identifies
the project files from which this host edition was prepared. Related
sources were separated by function so that including a header does not
pull in the rest of the driver.

| Files here | Project origin and changes | License |
| --- | --- | --- |
| `wire.h` | Integer accessors from `venice_fig_p201.h`, renamed for standalone inclusion. | BSD-2-Clause-Patent |
| `sta.h` | Ordinary data classification from `venice_fig_bn_txroute.h`, the current-index application rule from `venice_fig_bn_txidx.h`, descriptor selection from `venice_fig_p252.h` and receive version selection from `venice_fig_p254.h`. The host supplies validated capabilities and the current index. | BSD-2-Clause-Patent |
| `management.h` | Completion accounting from `venice_fig_mgmt_done.h`, using the standalone accessors and explicit input checks. | BSD-2-Clause-Patent |
| `release.h` | Queue geometry and pure status comparison from `venice_fig_p255.h`. Only caller-supplied values are compared. | BSD-2-Clause-Patent |
| `policy.h` | The opt-in and interface selection logic of `wifi_dhcp_core.h` from the v520 DHCP companion. The host edition takes logical interface roles from the caller. | BSD-2-Clause-Patent |
| `credits.h` | Standalone model of the project's cyclic distance and credit accounting in `venice_fig_p244.h` and `venice_fig_p248.h`. | MIT |
| `lease.h` | The project's portable DHCP lease observer from `lease.h`. The deployment-specific subnet was replaced by caller policy. The host supplies the independently observed address. | MIT |
| `tests/`, `Makefile` and documentation | HakiOS host fixtures, build instructions and documentation. | MIT |

The existing BSD-2-Clause-Patent indications have been retained. See
[BSD-2-Clause-Patent](../../../../../LICENSES/other/BSD-2-Clause-Patent) and
[MIT](../../LICENSE) for the terms. This standalone selection contains
no kernel or system-service integration, register programming, device
tables, radio images, live captures or personal configuration.
