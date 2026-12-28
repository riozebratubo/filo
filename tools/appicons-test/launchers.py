# Makes a folder of sample launchers for appicons_test.exe (review round 2,
# 2026-12-28): a Linux program's first bytes under a name with no extension,
# and a .desktop beside it whose Icon= is the case's.
#
#   python launchers.py <folder to make> <a .png to use>
#
# inside/   Icon=icon.png            in the program's folder: found
# sub/      Icon=pics/icon.png       under it: found
# whole/    Icon=<the folder>/icon.png   a whole path into the folder: found
# out/      Icon=../inside/icon.png  steps out: none
# away/     Icon=<another folder>/icon.png   a whole path elsewhere: none
# share/    Icon=//localhost/none/x.png      a share: none, and never asked
import os, shutil, sys

root, png = os.path.abspath(sys.argv[1]), sys.argv[2]
elf = b'\x7fELF\x02\x01\x01' + b'\0' * 9 + b'\x02\0' + b'\0' * 46   # 64 bytes: little-endian, an executable

def case(name, icon, pic=None):
    d = os.path.join(root, name)
    os.makedirs(d, exist_ok=True)
    open(os.path.join(d, 'prog'), 'wb').write(elf)
    icon = icon.replace('{dir}', d).replace('{root}', root)
    open(os.path.join(d, 'prog.desktop'), 'w', newline='\n').write('[Desktop Entry]\nType=Application\nName=Prog\nExec=prog\nIcon=%s\n' % icon)
    if pic:
        p = os.path.join(d, pic)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        shutil.copyfile(png, p)

case('inside', 'icon.png', 'icon.png')
case('sub', 'pics/icon.png', os.path.join('pics', 'icon.png'))
case('whole', '{dir}' + os.sep + 'icon.png', 'icon.png')
case('out', '../inside/icon.png')
case('away', '{root}' + os.sep + 'inside' + os.sep + 'icon.png')
case('share', '//localhost/none/x.png')
print(root)
