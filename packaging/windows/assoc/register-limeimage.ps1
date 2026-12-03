<#
  lime-image 绿色版：注册 ProgID / 打开方式 / 默认应用候选（当前用户，免管理员）
  同时注册右键菜单“批量转换图片”，以及资源管理器缩略图插件（lime_thumb.dll）。
  用法:
      powershell -ExecutionPolicy Bypass -File .\register-limeimage.ps1
      powershell -ExecutionPolicy Bypass -File .\register-limeimage.ps1 -NoContextMenu     # 不加右键菜单
      powershell -ExecutionPolicy Bypass -File .\register-limeimage.ps1 -ContextMenuOnly   # 只加右键菜单
      powershell -ExecutionPolicy Bypass -File .\register-limeimage.ps1 -RemoveContextMenu # 只删右键菜单
      powershell -ExecutionPolicy Bypass -File .\register-limeimage.ps1 -NoThumb           # 不注册缩略图插件
      powershell -ExecutionPolicy Bypass -File .\register-limeimage.ps1 -ThumbOnly         # 只注册缩略图插件
      powershell -ExecutionPolicy Bypass -File .\register-limeimage.ps1 -RemoveThumb       # 只移除缩略图插件
      powershell -ExecutionPolicy Bypass -File .\register-limeimage.ps1 -Unregister        # 全部撤销（含右键菜单与缩略图）
  Windows 11 上经典右键菜单在“显示更多选项”（Shift+F10）里。
#>
[CmdletBinding()]
param(
    [string]$ExePath,
    [string]$ThumbDllPath,
    [string]$AppName = 'Lime Image',
    [string[]]$Extensions = @(
        '.png','.jpg','.jpeg','.jpe','.jfif','.bmp','.dib','.gif','.apng','.webp','.avif','.avifs',
        '.tif','.tiff','.ico','.cur','.heic','.heif','.hif','.jxl','.tga','.icb','.vda','.vst',
        '.psd','.psb','.dds','.exr','.hdr','.j2k','.jp2','.jpf','.jpx','.pam','.pbm','.pgm',
        '.pnm','.ppm','.pcx','.qoi','.rgb','.sgi','.wbmp','.svg','.svgz','.cbz',
        # RAW
        '.3fr','.ari','.arw','.bay','.cap','.cr2','.cr3','.crw','.dcr','.dcs','.dng','.drf',
        '.eip','.erf','.fff','.iiq','.k25','.kdc','.mef','.mos','.mrw','.nef','.nrw','.orf',
        '.ori','.pef','.ptx','.pxn','.raf','.raw','.rw2','.rwl','.sr2','.srf','.srw','.x3f'),
    [switch]$Unregister,
    [switch]$NoContextMenu,
    [switch]$ContextMenuOnly,
    [switch]$RemoveContextMenu,
    [switch]$NoThumb,
    [switch]$ThumbOnly,
    [switch]$RemoveThumb,
    [string]$MenuText
)

$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Definition
if (-not $ExePath) {
    # 脚本在 assoc\ 子目录里，exe 在上级；也兼容脚本与 exe 同目录
    foreach ($c in @((Join-Path $here 'lime-image.exe'),
                     (Join-Path (Split-Path $here -Parent) 'lime-image.exe'))) {
        if (Test-Path $c) { $ExePath = $c; break }
    }
}
$removing = $Unregister -or $RemoveContextMenu -or $RemoveThumb
$needExe  = -not ($removing -or $ThumbOnly)
if ($ExePath) {
    $ExePath = (Resolve-Path $ExePath).Path
} elseif ($needExe) {
    # 注销或只操作缩略图时不需要 exe 存在
    throw "找不到 lime-image.exe，请用 -ExePath 指定"
}

if (-not $ThumbDllPath) {
    $thumbCandidates = @()
    if ($ExePath) {
        $thumbCandidates += (Join-Path (Split-Path $ExePath -Parent) 'lime_thumb.dll')
    }
    $thumbCandidates += (Join-Path $here 'lime_thumb.dll')
    $thumbCandidates += (Join-Path (Split-Path $here -Parent) 'lime_thumb.dll')
    foreach ($c in $thumbCandidates) {
        if (Test-Path $c) { $ThumbDllPath = $c; break }
    }
}
if ($ThumbDllPath) {
    $ThumbDllPath = (Resolve-Path $ThumbDllPath).Path
} elseif ($ThumbOnly) {
    throw "找不到 lime_thumb.dll，请用 -ThumbDllPath 指定"
}

$exeName   = if ($ExePath) { Split-Path $ExePath -Leaf } else { 'lime-image.exe' }
$classes   = 'Software\Classes'
$appKey    = "$classes\Applications\$exeName"
$capKey    = 'Software\LimeImage\Capabilities'
$progIdOf  = { param($e) 'LimeImage.Assoc.' + $e.TrimStart('.').ToUpper() }   # .png -> LimeImage.Assoc.PNG

# 资源管理器缩略图插件配置（须与 windows/thumb/thumb_provider.cpp 保持一致）
$thumbClsid    = '{B7D9E2C4-6A31-4F8B-9C4D-2E8A1F5B7C90}'
$thumbCategory = '{E357FCCD-A995-4576-B01F-234630154E96}'
$thumbExts     = @('.psd', '.psb', '.tga', '.icb', '.vda', '.vst', '.exr', '.hdr', '.jxl')

# --- .NET 原生注册表辅助（比 PowerShell Provider Cmdlet 快 10~30 倍）---------
$hkcu = [Microsoft.Win32.Registry]::CurrentUser
$strKind = [Microsoft.Win32.RegistryValueKind]::String

function Set-RegVal([string]$subKey, [string]$name, [string]$value) {
    $k = $hkcu.CreateSubKey($subKey, $true)
    try { $k.SetValue($name, $value, $strKind) } finally { $k.Dispose() }
}

function Del-RegTree([string]$subKey) {
    $hkcu.DeleteSubKeyTree($subKey, $false)
}

function Del-RegVal([string]$subKey, [string]$name) {
    $k = $hkcu.OpenSubKey($subKey, $true)
    if ($k) {
        try { $k.DeleteValue($name, $false) } finally { $k.Dispose() }
    }
}

function Notify-ShellChanged {
    try {
        if (-not ('LimeShellNotify' -as [type])) {
            Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class LimeShellNotify {
    [DllImport("shell32.dll")]
    public static extern void SHChangeNotify(int wEventId, uint uFlags, IntPtr dwItem1, IntPtr dwItem2);
}
'@
        }
        # SHCNE_ASSOCCHANGED = 0x08000000
        [LimeShellNotify]::SHChangeNotify(0x08000000, 0, [IntPtr]::Zero, [IntPtr]::Zero)
    } catch {}
}

# --- 右键菜单：批量转换 -------------------------------------------------------
$verb = 'LimeImage.Batch'
# 压缩包（.cbz）不是单张图片，不进批量菜单
$batchExts = $Extensions | Where-Object { $_ -ne '.cbz' }

function Remove-ContextMenu {
    $sfaKey = $hkcu.OpenSubKey("$classes\SystemFileAssociations", $false)
    if ($sfaKey) {
        try {
            foreach ($sub in $sfaKey.GetSubKeyNames()) {
                Del-RegTree "$classes\SystemFileAssociations\$sub\shell\$verb"
            }
        } finally { $sfaKey.Dispose() }
    }
    Del-RegTree "$classes\Directory\shell\$verb"
    Del-RegTree "$classes\Directory\Background\shell\$verb"
}

function Add-ContextMenu {
    if (-not $MenuText) {
        # 优先跟程序内选的语言（exe 同目录 settings.json），其次是系统显示语言
        $lang = $null
        $cfg = Join-Path (Split-Path $ExePath -Parent) 'settings.json'
        if (Test-Path $cfg) {
            try { $lang = (Get-Content $cfg -Raw -Encoding UTF8 | ConvertFrom-Json).language } catch {}
        }
        if (-not $lang) { $lang = (Get-UICulture).Name }
        $MenuText = switch -Wildcard ($lang) {
            'zh-Hant*' { '批次轉換圖片' ; break }
            'zh-TW'    { '批次轉換圖片' ; break }
            'zh-HK'    { '批次轉換圖片' ; break }
            'zh*'      { '批量转换图片' ; break }
            'ja*'      { '画像を一括変換' ; break }
            'ko*'      { '이미지 일괄 변환' ; break }
            default    { 'Batch convert images' ; break }
        }
    }
    function Set-Verb([string]$key, [string]$arg, [switch]$Multi) {
        $k = $hkcu.CreateSubKey($key, $true)
        try {
            $k.SetValue('MUIVerb', $MenuText, $strKind)
            $k.DeleteValue('Icon', $false)
            # 默认（Document）超过 15 个选中项菜单会消失；Player 不限数量
            if ($Multi) { $k.SetValue('MultiSelectModel', 'Player', $strKind) }
        } finally { $k.Dispose() }
        Set-RegVal "$key\command" '' "`"$ExePath`" --batch `"$arg`""
    }
    foreach ($e in $batchExts) {
        Set-Verb "$classes\SystemFileAssociations\$e\shell\$verb" '%1' -Multi
    }
    Set-Verb "$classes\Directory\shell\$verb" '%1' -Multi
    # 空白处没有选中项，用 %V（当前文件夹）
    Set-Verb "$classes\Directory\Background\shell\$verb" '%V'
    Write-Host "右键菜单已添加：$MenuText（图片 $($batchExts.Count) 种 + 文件夹 + 文件夹空白处）"
}

# --- 资源管理器缩略图插件 -----------------------------------------------------
function Remove-ThumbnailProvider {
    foreach ($e in $thumbExts) {
        $sub = "$classes\$e\ShellEx\$thumbCategory"
        $k = $hkcu.OpenSubKey($sub, $false)
        if ($k) {
            $cur = $k.GetValue('', $null)
            $k.Dispose()
            if (-not $cur -or $cur -ieq $thumbClsid) {
                Del-RegTree $sub
            }
        }
    }
    Del-RegTree "$classes\CLSID\$thumbClsid"
}

function Add-ThumbnailProvider {
    if (-not $ThumbDllPath -or -not (Test-Path -LiteralPath $ThumbDllPath)) {
        Write-Warning '未找到 lime_thumb.dll，跳过资源管理器缩略图注册。'
        return
    }
    $clsidKey = "$classes\CLSID\$thumbClsid"
    Set-RegVal $clsidKey '' 'Lime Image Thumbnail Provider'
    $inproc = $hkcu.CreateSubKey("$clsidKey\InprocServer32", $true)
    try {
        $inproc.SetValue('', $ThumbDllPath, $strKind)
        $inproc.SetValue('ThreadingModel', 'Apartment', $strKind)
    } finally { $inproc.Dispose() }
    foreach ($e in $thumbExts) {
        Set-RegVal "$classes\$e\ShellEx\$thumbCategory" '' $thumbClsid
    }
    Write-Host "缩略图插件已注册：$ThumbDllPath（$($thumbExts -join ', ')）"
}

if ($Unregister) {
    Remove-ContextMenu
    Remove-ThumbnailProvider
    foreach ($e in $Extensions) {
        $progId = & $progIdOf $e
        Del-RegTree "$classes\$progId"
        Del-RegVal "$classes\$e\OpenWithProgids" $progId
    }
    Del-RegTree $appKey
    Del-RegTree 'Software\LimeImage'
    Del-RegVal 'Software\RegisteredApplications' $AppName
    Notify-ShellChanged
    Write-Host '已注销 lime-image 关联、右键菜单和缩略图插件。' -ForegroundColor Yellow
    return
}

if ($RemoveContextMenu) {
    Remove-ContextMenu
    Write-Host '已移除右键菜单。' -ForegroundColor Yellow
    return
}

if ($ContextMenuOnly) {
    Remove-ContextMenu
    Add-ContextMenu
    return
}

if ($RemoveThumb) {
    Remove-ThumbnailProvider
    Notify-ShellChanged
    Write-Host '已移除资源管理器缩略图插件。' -ForegroundColor Yellow
    return
}

if ($ThumbOnly) {
    Add-ThumbnailProvider
    Notify-ShellChanged
    return
}

# --- 1) Applications\lime-image.exe : 出现在“打开方式”列表 -------------------
Set-RegVal $appKey 'FriendlyAppName' $AppName
Set-RegVal "$appKey\shell\open\command" '' "`"$ExePath`" `"%1`""
$stKey = $hkcu.CreateSubKey("$appKey\SupportedTypes", $true)
try {
    foreach ($e in $Extensions) { $stKey.SetValue($e, '', $strKind) }
} finally { $stKey.Dispose() }

# --- 2) 每个扩展名一个 ProgID（系统默认应用必需）------------------------------
$iconVal = "`"$ExePath`",0"
$cmdVal  = "`"$ExePath`" `"%1`""
foreach ($e in $Extensions) {
    $progId = & $progIdOf $e
    $typeDesc = "$AppName $($e.TrimStart('.').ToUpper()) File"
    $pk = $hkcu.CreateSubKey("$classes\$progId", $true)
    try {
        $pk.SetValue('', $typeDesc, $strKind)
        $pk.SetValue('FriendlyTypeName', $typeDesc, $strKind)
    } finally { $pk.Dispose() }
    Set-RegVal "$classes\$progId\DefaultIcon" '' $iconVal
    Set-RegVal "$classes\$progId\shell\open\command" '' $cmdVal
    Set-RegVal "$classes\$e\OpenWithProgids" $progId ''
}

# --- 3) Capabilities：让“设置 → 默认应用”能按 App 一次性“设为默认值” ---------
$ck = $hkcu.CreateSubKey($capKey, $true)
try {
    $ck.SetValue('ApplicationName', $AppName, $strKind)
    $ck.SetValue('ApplicationDescription', '轻量看图工具（绿色版）', $strKind)
    $ck.SetValue('ApplicationIcon', $iconVal, $strKind)
} finally { $ck.Dispose() }
$faKey = $hkcu.CreateSubKey("$capKey\FileAssociations", $true)
try {
    foreach ($e in $Extensions) { $faKey.SetValue($e, (& $progIdOf $e), $strKind) }
} finally { $faKey.Dispose() }
Set-RegVal 'Software\RegisteredApplications' $AppName $capKey

# --- 4) 右键菜单 ---------------------------------------------------------------
Remove-ContextMenu
if (-not $NoContextMenu) { Add-ContextMenu }

# --- 5) 资源管理器缩略图插件 (PSD/PSB/TGA/EXR/HDR/JXL) -------------------------
if (-not $NoThumb) { Add-ThumbnailProvider }

# 全程只在末尾广播一次关联变更通知
Notify-ShellChanged

Write-Host "注册完成：$ExePath" -ForegroundColor Green
Write-Host "ProgID 示例: $(& $progIdOf '.png')，共 $($Extensions.Count) 个扩展名"
