#ifndef GAME_EDITOR_TEXSTUDIO_FIREWALL_H
#define GAME_EDITOR_TEXSTUDIO_FIREWALL_H

// TexStudio: Windows Firewall allow rules for the TexStudio programs (Windows only; elsewhere nothing to do)

// true when the allow rules of the two servers are there (runs netsh hidden, ~0.2 s)
bool TexStudioFirewallRulesPresent();
// starts netsh as administrator (Windows asks once) adding the rules for the programs in pFolder;
// returns a handle to poll with TexStudioFirewallDone, nullptr when it could not start (or "No")
void *TexStudioFirewallAddRules(const char *pFolder);
// true when finished (the handle is closed then)
bool TexStudioFirewallDone(void *pHandle);

#endif
