// Credentials for the native tests: fake_yara.py imitates this rule when a rule file is named creds.yar. The string
// ids say nothing of credentials, so only the matched values can tell native.yara to mask them.
rule Credentials
{
    strings:
        $s0 = /password=[^\s\x00]+/
        $s1 = /Authorization: Basic [A-Za-z0-9+\/=]+/
        $s2 = /Cookie: session=[^\s\x00;]+/
    condition:
        any of them
}
