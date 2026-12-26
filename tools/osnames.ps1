# Renames Windows' own names for the values Filo's records carry to the ones
# src/os.h gives them (the same numbers), in the code of the files named --
# comments are left as written. For a shared module on its way off <windows.h>.
#
#   pwsh tools\osnames.ps1 src\props.cpp src\tree.cpp [-Types]
#
# -Types also turns DWORD into uint32_t, ULONGLONG into uint64_t and
# INVALID_FILE_ATTRIBUTES tests into os::kAttrNone ones (always done).
# A name of those families it has no word for is reported and left.
param([Parameter(Mandatory, Position = 0, ValueFromRemainingArguments)][string[]]$Files, [switch]$Types)
$ErrorActionPreference = 'Stop'
$map = [ordered]@{
    'FILE_ATTRIBUTE_READONLY' = 'os::kAttrReadOnly'; 'FILE_ATTRIBUTE_HIDDEN' = 'os::kAttrHidden'
    'FILE_ATTRIBUTE_SYSTEM' = 'os::kAttrSystem'; 'FILE_ATTRIBUTE_DIRECTORY' = 'os::kAttrDir'
    'FILE_ATTRIBUTE_ARCHIVE' = 'os::kAttrArchive'; 'FILE_ATTRIBUTE_NORMAL' = 'os::kAttrNormal'
    'FILE_ATTRIBUTE_TEMPORARY' = 'os::kAttrTemporary'; 'FILE_ATTRIBUTE_REPARSE_POINT' = 'os::kAttrLink'
    'FILE_ATTRIBUTE_COMPRESSED' = 'os::kAttrCompressed'; 'FILE_ATTRIBUTE_OFFLINE' = 'os::kAttrOffline'
    'FILE_ATTRIBUTE_NOT_CONTENT_INDEXED' = 'os::kAttrNotIndexed'; 'FILE_ATTRIBUTE_ENCRYPTED' = 'os::kAttrEncrypted'
    'FILE_ATTRIBUTE_PINNED' = 'os::kAttrPinned'; 'FILE_ATTRIBUTE_UNPINNED' = 'os::kAttrUnpinned'
    'INVALID_FILE_ATTRIBUTES' = 'os::kAttrNone'
    'ERROR_SUCCESS' = 'os::err::none'; 'ERROR_INVALID_FUNCTION' = 'os::err::bad_function'
    'ERROR_FILE_NOT_FOUND' = 'os::err::not_found'; 'ERROR_PATH_NOT_FOUND' = 'os::err::path_not_found'
    'ERROR_ACCESS_DENIED' = 'os::err::access_denied'; 'ERROR_INVALID_DRIVE' = 'os::err::bad_drive'
    'ERROR_NOT_SAME_DEVICE' = 'os::err::not_same_device'; 'ERROR_NO_MORE_FILES' = 'os::err::no_more'
    'ERROR_WRITE_PROTECT' = 'os::err::write_protect'; 'ERROR_NOT_READY' = 'os::err::not_ready'
    'ERROR_GEN_FAILURE' = 'os::err::failure'; 'ERROR_SHARING_VIOLATION' = 'os::err::in_use'
    'ERROR_HANDLE_EOF' = 'os::err::end_of_file'; 'ERROR_HANDLE_DISK_FULL' = 'os::err::handle_full'
    'ERROR_NOT_SUPPORTED' = 'os::err::not_supported'; 'ERROR_BAD_NETPATH' = 'os::err::bad_net_path'
    'ERROR_DEV_NOT_EXIST' = 'os::err::no_device'; 'ERROR_UNEXP_NET_ERR' = 'os::err::net_error'
    'ERROR_NETNAME_DELETED' = 'os::err::net_name_gone'; 'ERROR_BAD_NET_NAME' = 'os::err::bad_net_name'
    'ERROR_FILE_EXISTS' = 'os::err::file_exists'; 'ERROR_INVALID_PARAMETER' = 'os::err::bad_parameter'
    'ERROR_DISK_FULL' = 'os::err::disk_full'; 'ERROR_INVALID_NAME' = 'os::err::bad_name'
    'ERROR_DIR_NOT_EMPTY' = 'os::err::not_empty'; 'ERROR_BAD_PATHNAME' = 'os::err::bad_path'
    'ERROR_BUSY' = 'os::err::busy'; 'ERROR_ALREADY_EXISTS' = 'os::err::exists'
    'ERROR_FILENAME_EXCED_RANGE' = 'os::err::name_too_long'; 'ERROR_MORE_DATA' = 'os::err::more_data'
    'ERROR_NO_MORE_ITEMS' = 'os::err::no_more_items'; 'ERROR_DIRECTORY' = 'os::err::not_a_folder'
    'ERROR_OPERATION_ABORTED' = 'os::err::aborted'; 'ERROR_IO_PENDING' = 'os::err::pending'
    'ERROR_DEVICE_NOT_CONNECTED' = 'os::err::unplugged'; 'ERROR_CANCELLED' = 'os::err::cancelled'
    'ERROR_NETWORK_UNREACHABLE' = 'os::err::net_unreachable'; 'ERROR_DISK_QUOTA_EXCEEDED' = 'os::err::over_quota'
}
if ($Types) { $map['DWORD'] = 'uint32_t'; $map['ULONGLONG'] = 'uint64_t' }
$names = '\b(' + (($map.Keys | Sort-Object Length -Descending) -join '|') + ')\b'
foreach ($f in $Files) {
    $path = (Resolve-Path $f).Path
    $text = [IO.File]::ReadAllText($path)
    $eol  = if ($text.Contains("`r`n")) { "`r`n" } else { "`n" }
    $lines = $text -split "`r?`n"
    $n = 0; $left = @{}
    for ($i = 0; $i -lt $lines.Length; $i++) {
        $line = $lines[$i]
        # The code of the line: up to a // that starts a comment (after a space, or first).
        $cm   = [regex]::Match($line, '(^|\s)//')
        $code = if ($cm.Success) { $line.Substring(0, $cm.Index + $cm.Groups[1].Length) } else { $line }
        $rest = $line.Substring($code.Length)
        $new  = [regex]::Replace($code, $names, { param($m) $script:n++; $map[$m.Value] })
        foreach ($u in [regex]::Matches($new, '\b(ERROR_[A-Z_0-9]+|FILE_ATTRIBUTE_[A-Z_]+)\b')) { $left[$u.Value] = 1 }
        $lines[$i] = $new + $rest
    }
    if ($n) { [IO.File]::WriteAllText($path, ($lines -join $eol)) }
    "{0,4} renamed  {1}{2}" -f $n, (Split-Path $path -Leaf), $(if ($left.Count) { '   left: ' + (($left.Keys | Sort-Object) -join ' ') })
}
