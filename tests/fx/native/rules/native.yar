// Rules for the native tests (fake_yara.py imitates them; they also run as they are with real YARA).

rule Elf_File
{
    meta:
        description = "an ELF image: executable, shared library or core file"
    strings:
        $magic = { 7F 45 4C 46 }
    condition:
        $magic at 0
}

rule Aws_Access_Key_Id
{
    meta:
        description = "an AWS access key id embedded in the file, as text or as UTF-16 text"
    strings:
        $key = /(AKIA|ASIA)[A-Z0-9]{16}/
        $blob = { 41 4B 49 41 [16] }
        $w = /A\x00K\x00I\x00A\x00([A-Z0-9]\x00){16}/
    condition:
        any of them
}
