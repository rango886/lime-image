<#
  Lime Image 文件关联菜单（由 setup.bat 调用）。
  菜单放在 PowerShell 里而不是 bat：cmd 在 chcp 65001 下解析含中文的行会错位，
  导致整行被拆开当命令执行。所以 setup.bat 只保留纯 ASCII。
  用法: setup.bat [1|2|3|4|5|6]   不带参数时显示菜单
#>
param([string]$Choice)

$here   = Split-Path -Parent $MyInvocation.MyCommand.Definition
$root   = Split-Path -Parent $here
$reg    = Join-Path $here 'register-limeimage.ps1'
$exe    = Join-Path $root 'lime-image.exe'
$host.UI.RawUI.WindowTitle = 'Lime Image 文件关联'

function Invoke-Reg([hashtable]$RegParams) {
    try {
        & $reg @RegParams
        return $true
    } catch {
        Write-Host $_ -ForegroundColor Red
        return $false
    }
}

function Invoke-Choice([string]$sel, [bool]$interactive) {
    switch ($sel) {
        '1' {
            $ok = Invoke-Reg @{}
            if ($ok -and $interactive) {
                Write-Host ''
                Write-Host '正在打开 Windows「默认应用」设置：请搜索 "Lime Image" 并点击「设为默认值」。' -ForegroundColor Cyan
                try { Start-Process 'ms-settings:defaultapps' } catch {}
            }
            $ok
        }
        '2' { Invoke-Reg @{ Unregister = $true } }
        '3' { Invoke-Reg @{ ContextMenuOnly = $true } }
        '4' { Invoke-Reg @{ RemoveContextMenu = $true } }
        '5' { Invoke-Reg @{ ThumbOnly = $true } }
        '6' { Invoke-Reg @{ RemoveThumb = $true } }
        default { $null }
    }
}

function Finish([bool]$ok) {
    if ($ok) {
        Write-Host ''
        Write-Host '[完成]' -ForegroundColor Green
    } else {
        Write-Host ''
        Write-Host '[失败] 上一步返回了错误，请看上面的输出。' -ForegroundColor Red
    }
}

# 带参数：直接执行，不显示菜单（不自动弹系统设置窗，方便脚本静默调用）
if ($Choice) {
    $r = Invoke-Choice $Choice $false
    if ($null -eq $r) { Write-Host "无效选项: $Choice" -ForegroundColor Red; exit 2 }
    Finish $r
    exit ([int](-not $r))
}

while ($true) {
    Clear-Host
    Write-Host '=========================================================='
    Write-Host "   Lime Image 文件关联    $exe"
    Write-Host '=========================================================='
    Write-Host '  1  注册应用、右键菜单与缩略图 (并打开系统「默认应用」设置)'
    Write-Host '  2  取消全部关联               (含右键菜单与缩略图)'
    Write-Host '  3  只添加右键菜单「批量转换图片」'
    Write-Host '  4  只移除右键菜单'
    Write-Host '  5  只开启文件夹缩略图预览     (PSD/PSB/TGA/EXR/HDR/JXL)'
    Write-Host '  6  只移除文件夹缩略图预览'
    Write-Host '  0  退出'
    Write-Host '----------------------------------------------------------'
    $sel = (Read-Host '请选择 [1]').Trim()
    if (-not $sel) { $sel = '1' }
    if ($sel -eq '0') { exit 0 }

    $r = Invoke-Choice $sel $true
    if ($null -eq $r) {
        Write-Host "无效选项: $sel" -ForegroundColor Yellow
        Start-Sleep -Seconds 2
        continue
    }
    Finish $r
    if (-not $r) { Read-Host '按 Enter 退出' | Out-Null; exit 1 }
    Write-Host ''
    $a = Read-Host '按 Enter 返回菜单，输入 q 退出'
    if ($a -eq 'q') { exit 0 }
}
