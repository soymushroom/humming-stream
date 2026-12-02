# Windows Sandbox network isolation: feasible options (Microsoft primary-source findings)

Question: how can a running Windows Sandbox on a shared Windows 11 Pro host be kept from reaching the host and the LAN, with the effect confined to the Sandbox? No configuration was changed, no traffic was tested, and no guest software was run. Everything below is read from Microsoft Learn pages (fetched 2026-11-30). Cited as **[n]** with the URLs at the end.

Observed on the user's machine (given in the request, not verified here):
- Get-NetFirewallHyperVVMCreator returns 0 items.
- ActiveStore has 0 items.
- The HNS "Default Switch" is an ICS network with 1 endpoint.
- Networking is enabled, no shared folder, clipboard disabled.

## Evidence status after the research

The Microsoft documentation findings below were gathered on 2026-11-30. No Windows Sandbox, firewall, ICS, or HNS configuration was changed or tested during later application work through 2026-12-02. The machine details above remain user-reported observations, not measurements from this research.

The [application setup guide](../../README.md) describes separate project directories for the host's score database and plugin state. That separation does not isolate Windows Sandbox networking, Kontakt settings, caches, or licensing state. The [synthetic host and browser verification](../verification/synthetic-ui-vertical.md) tests application playback and PCM flow. It does not test Sandbox or host firewall behavior.

No Sandbox-specific Hyper-V firewall creator, filtering rule, host-firewall behavior, or live network change is confirmed here. The documented `.wsb` networking setting applies when a Sandbox starts. This document does not recommend changing shared host firewall or ICS settings, restarting a running Sandbox, or attaching a custom switch. Treat those options as unverified until separately tested on the target Windows build.

## 1. Short answer

| Approach | Documented by Microsoft? | Confined to Sandbox? | Affects the running Sandbox? |
|---|---|---|---|
| A. `.wsb` `<Networking>Disable</Networking>` | Yes [2][3] | Yes, per launch | **No.** Applies only to a newly started Sandbox |
| B. Hyper-V firewall rule or setting scoped to a VMCreatorId | Mechanism documented [1][5][6]. **Sandbox support not documented** | Per creator, not per instance | Unknown. Not verifiable from the docs |
| C. Host Windows Firewall / ICS | Not documented for this purpose | Depends on the change | Unknown |
| D. Separate physical or external network (VLAN, router) | Not documented for Sandbox | Not limited to Sandbox | Depends on the change |
| E. Full Hyper-V VM on a Private/Internal switch | Yes [7] (a different product, not Sandbox) | Per switch, subject to its connections | Not applicable |

**Feasibility.**
- Approach A is the documented per-launch Sandbox setting to disable networking. Changing to that configuration means closing and restarting the Sandbox, which discards its contents; it does not permit internet access for activation.
- Hyper-V firewall (B) is the right tool in principle, but the Microsoft documentation names only WSL as a VM creator. It does not say Windows Sandbox registers one.
- The user's empirical result, 0 creators while a Sandbox is running, points toward Sandbox **not** being registered. That is an inference, not a documented fact.

## 2. Hyper-V firewall: support, version, scope

- **Version.** "Starting in Windows 11, version 22H2, Hyper-V firewall is a network firewall solution that enables filtering of inbound and outbound traffic to/from containers hosted by Windows, including the Windows Subsystem for Linux (WSL)." [1]
- **Scope.**
  - "Hyper-V firewall rules are enabled per *VMCreatorId*." [1]
  - The only creator ID the page names is WSL, `{40E0AC32-46A5-438A-A0B2-2B479E8F2E90}`. [1]
  - The page never mentions Windows Sandbox and gives no Sandbox VMCreatorId.
  - The "containers hosted by Windows" wording is general. It does not establish Sandbox support. **Unverified.**
- **Creator enumeration.**
  - Get-NetFirewallHyperVVMCreator "returns the instances of the Hyper-V firewall VM creators on the system", and the cmdlet is used "to query the list of creators currently on the system". [5]
  - "A rule can be scoped to a specific VM creator even if it is not yet on the system." [5]
  - The reported empty list yielded no creator to target in this check. A rule could still be written for a GUID. The docs give no GUID for Sandbox, so none can be cited or invented.
- **Settings are per creator, not per instance.** Set-NetFirewallHyperVVMSetting applies to "all Hyper-V firewall ports created by a specific Hyper-V firewall VM creator". [6] Any rule or setting would hit every VM from that creator, not one Sandbox.
- **Defaults.** DefaultInboundAction and DefaultOutboundAction default to Block. AllowHostPolicyMerge defaults to True. [6] AllowHostPolicyMerge controls whether host firewall profile settings and 5-tuple-based host rules also apply to Hyper-V firewall. [6]
- **Direction.** Rules have `-Direction Inbound|Outbound` (default Inbound), `-RemoteAddresses`, `-RemotePorts`, `-Protocol`, `-Action Allow|Block`, `-Profiles`, `-VMCreatorId` and `-RulePriority`. By default Block rules take precedence over Allow. [5][8] The cmdlet's example text says outbound rules block traffic "from applicable Hyper-V VMs". [8]
- **Policy store.** `-PolicyStore ActiveStore` "returns the *applied* settings". [1] An empty ActiveStore is consistent with nothing being registered or applied.
- **Management.**
  - Hyper-V firewall is not configurable through Group Policy. Use PowerShell or the Firewall CSP. [1]
  - The cmdlet pages carry only Windows Server 2022 and 2025 monikers, so the client-OS build requirement is stated only in [1] (Windows 11 22H2 or later). [5][8]
  - Whether this host's build qualifies is **not checked**.

## 3. Windows Sandbox configuration: networking

- **Values.** `<Networking>` accepts Enable, Disable or Default. [3]
- **Default.** "enables networking by creating a virtual switch on the host and connects the sandbox to it via a virtual NIC." [3] The overview says "The sandbox uses the Hyper-V default switch." [2]
- **Risk.** "Enabling networking can expose untrusted applications to the internal network." [2][3]
- **Disable.** "Disables networking in the sandbox", to "decrease the attack surface". [3] The sample config sets `<Networking>Disable</Networking>`. [4]
- **No finer control documented.** There is no option to choose a switch, restrict destinations or use a private switch. The configuration list covers vGPU, networking, mapped folders, logon command, audio, video, protected client, printer, clipboard and memory. [3]
- **Applied at start only.** The config is read when the Sandbox starts: double-click a `.wsb` file, or `wsb start --config "<Configuration><Networking>Disabled</Networking></Configuration>"`. [3][9] No documented command changes networking on a running Sandbox. The `wsb` CLI (Windows 11 24H2 or later) offers start, list, exec, stop, share, connect and ip, and none of them changes networking. [9]
  - Note: the CLI page's example spells the value `Disabled`, while the config page says `Disable`. Use the config page's `Disable`. [3][9]
- **Running Sandbox.** "The sandbox is temporary; closing it deletes all software, files, and state." [2] Starting a Sandbox with different settings therefore means closing the current one first, and its state is lost.
  - The overview says "Windows Sandbox currently doesn't allow multiple instances to run simultaneously." [2]
  - The 24H2 CLI page implies a "list" of sessions and IDs. [9]
  - The two pages are inconsistent. Whether a second instance with other settings could run next to the current one is **unverified**.
- **Clipboard setting.** The user's disabled clipboard is a different setting from networking. [3]
- **Protected Client.** It runs the Sandbox in AppContainer Isolation, which the page says provides "Credential, Device, File, Network, Process, and Window isolation". [3] The page does not say it restricts the Sandbox's guest NIC. It "may restrict" copy/paste. This is **not documented as a network control**.

## 4. Host firewall and ICS NAT: limits

- No Microsoft Learn page was found that describes Windows Defender Firewall on the host filtering traffic that the Default Switch (ICS) forwards for a Sandbox guest. The Hyper-V firewall page is the documented route for filtering VM traffic. [1]
- AllowHostPolicyMerge [6] says that when True, host firewall profile settings and 5-tuple host rules are applied to Hyper-V firewall. This applies only to creators that Hyper-V firewall covers. It does not show that host rules filter Sandbox's ICS-forwarded traffic.
- Ordinary host rules cannot be assumed to cover NAT-forwarded guest traffic. **Unverified.** An empirical test would be needed, and none was run.
- The WSL networking page says remote-IP connections to NAT'd WSL are treated like LAN connections. [10] It says nothing about Sandbox.
- Microsoft's NAT page describes NAT as a flow-table mapping using the host's IP address and a port. It says one NAT network is allowed per host. [11] It is a WinNAT page and does not describe the HNS Default Switch's ICS implementation. Whether Default Switch ICS can filter by destination is **not documented there**.
- Because the guest reaches the LAN by NAT through the host, a LAN host sees the host's IP address. Source-based LAN controls (router rules for the host) would therefore also affect the host itself. This is an inference, not from the docs.

## 5. External or isolated networks

- The documented Hyper-V switch types are external, internal and private. [7]
  - Private: only the VMs on the host, and no host-to-VM networking.
  - Internal: the VMs plus the host.
- The Sandbox page documents no way to attach a Sandbox to such a switch. Its network is the Default Switch or none. [2][3]
- A full Hyper-V VM on a Private switch would give a network-isolated guest. [7] That is a different product with its own setup and licensing, and the Hyper-V feature is not confirmed to be enabled here. It would also not be the current Sandbox.
- A separate physical network (a different router or VLAN for the host) is outside Microsoft's Sandbox documentation. It would not isolate only the Sandbox, because Sandbox traffic leaves via the host NIC.
- The Windows Sandbox overview says each launch is a fresh, disposable instance. [2]

## 6. Does a change affect the currently running Sandbox?

- **A (`.wsb` Disable).** Applies only to the next launch. The running Sandbox is untouched, but it has to be closed to switch, and then its state is lost. [2][3]
- **B (Hyper-V firewall).** The docs do not say whether a rule applies live to ports of an already-running VM, or whether Sandbox ports are covered at all. Rules and settings are per creator, so every VM of that creator is affected. [6] **Unverified.**
- **C (host firewall or ICS changes).** Depending on the changes, these can affect the host or other guests using shared infrastructure; their scope and effectiveness for Sandbox need verification. Per the reported observation the Default Switch has one endpoint. Changing shared infrastructure risks affecting host connectivity.
- The least invasive, documented path is A at the next start, with no host configuration change.

## 7. Not confirmed

- Whether Windows Sandbox registers a Hyper-V firewall VM creator, and its GUID. The user's 0-creator result suggests it does not.
- The Windows build of the host, and whether it is 22H2 or later.
- Whether Hyper-V firewall rules apply live to an already-running VM's ports.
- Whether host Windows Firewall filters the Default Switch's ICS-forwarded guest traffic, and in which direction.
- Whether more than one Sandbox can run at once, given the conflicting documentation. [2][9]
- Whether a custom virtual switch or a Private switch can be attached to Windows Sandbox. No documentation was found.
- Behavior of the ICS/HNS Default Switch (any destination filtering). No primary source was found.
- Any change to the guest's network state after a config change, because nothing was tested.

## Sources (all Microsoft Learn)

1. Hyper-V Firewall: <https://learn.microsoft.com/en-us/windows/security/operating-system-security/network-security/windows-firewall/hyper-v-firewall>
2. Windows Sandbox overview: <https://learn.microsoft.com/en-us/windows/security/application-security/application-isolation/windows-sandbox/>
3. Use and configure Windows Sandbox (.wsb): <https://learn.microsoft.com/en-us/windows/security/application-security/application-isolation/windows-sandbox/windows-sandbox-configure-using-wsb-file>
4. Windows Sandbox sample configuration files: <https://learn.microsoft.com/en-us/windows/security/application-security/application-isolation/windows-sandbox/windows-sandbox-sample-configuration>
5. Get-NetFirewallHyperVVMCreator: <https://learn.microsoft.com/en-us/powershell/module/netsecurity/get-netfirewallhypervvmcreator>
6. Set-NetFirewallHyperVVMSetting: <https://learn.microsoft.com/en-us/powershell/module/netsecurity/set-netfirewallhypervvmsetting?view=windowsserver2025-ps>
7. Plan for Hyper-V networking: <https://learn.microsoft.com/en-us/windows-server/virtualization/hyper-v/plan/plan-hyper-v-networking-in-windows-server>
8. New-NetFirewallHyperVRule: <https://learn.microsoft.com/en-us/powershell/module/netsecurity/new-netfirewallhypervrule?view=windowsserver2025-ps>
9. Windows Sandbox command line: <https://learn.microsoft.com/en-us/windows/security/application-security/application-isolation/windows-sandbox/windows-sandbox-cli>
10. Accessing network applications with WSL: <https://learn.microsoft.com/en-us/windows/wsl/networking>
11. Set up a NAT network: <https://learn.microsoft.com/en-us/windows-server/virtualization/hyper-v/setup-nat-network>
