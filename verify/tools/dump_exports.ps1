# 「真实 DLL 到手即检」—— 在 Windows 机器上 30 秒完成导出表比对
# 用法（在仓库根目录，PowerShell）：
#   .\verify\tools\dump_exports.ps1 -Arch x64 -Ref C:\path\to\真实libcef.dll -Proxy .\bin\x64\libcef.dll
#
# 原理：只用 PowerShell 自带功能枚举真实 DLL 的导出函数名与序号，
#       与仓库内 src/exports_pragma_*.h + src/exports_*.def 的期望值比对。
# 不依赖 Python / dumpbin（Windows 家用机可能没有 dumpbin）。

param(
    [Parameter(Mandatory = $true)][ValidateSet('x86', 'x64')][string]$Arch,
    [Parameter(Mandatory = $true)][string]$Ref,
    [Parameter(Mandatory = $true)][string]$Proxy
)

$ErrorActionPreference = 'Stop'
$Root = Split-Path -Parent $PSScriptRoot | Split-Path -Parent

function Get-PeExports([string]$Path) {
    # 完整 PE 导出表解析（支持 x86/x64），返回 @{ name = ordinal }
    $bytes = [System.IO.File]::ReadAllBytes($Path)
    $br = New-Object System.IO.BinaryReader( `
        [System.IO.MemoryStream]::new(, [byte[]]$bytes))
    $ms = $br.BaseStream

    if ($bytes[0] -ne 0x4D -or $bytes[1] -ne 0x5A) { throw '不是 PE 文件' }
    $ms.Position = 0x3C
    $e_lfanew = $br.ReadUInt32()
    $ms.Position = $e_lfanew
    if ($br.ReadUInt32() -ne 0x4550) { throw '缺少 PE 签名' }

    $coff = $e_lfanew + 4
    $ms.Position = $coff + 2
    $numSections = $br.ReadUInt16()
    $ms.Position = $coff + 16
    $optSize = $br.ReadUInt16()
    $opt = $coff + 20
    $ms.Position = $opt
    $magic = $br.ReadUInt16()
    $ddOff = switch ($magic) { 0x10B { $opt + 96 } 0x20B { $opt + 112 }
        default { throw ('未知 PE magic 0x{0:X}' -f $magic) } }

    $ms.Position = $ddOff
    $expRva = $br.ReadUInt32()
    $expSize = $br.ReadUInt32()
    if ($expRva -eq 0) { throw '该 DLL 没有导出表' }

    $secOff = $opt + $optSize
    $sections = @()
    for ($i = 0; $i -lt $numSections; $i++) {
        $ms.Position = $secOff + $i * 40 + 8
        $vsize = $br.ReadUInt32(); $vaddr = $br.ReadUInt32()
        $rawsz = $br.ReadUInt32(); $rawptr = $br.ReadUInt32()
        $sections += , @($vaddr, [Math]::Max($vsize, $rawsz), $rawptr)
    }
    function RvaToOff([uint32]$Rva) {
        foreach ($s in $sections) {
            if ($Rva -ge $s[0] -and $Rva -lt ($s[0] + $s[1])) { return $Rva - $s[0] + $s[2] }
        }
        throw ('RVA 0x{0:X} 不在节内' -f $Rva)
    }

    $d = RvaToOff $expRva
    $ms.Position = $d + 16
    $numNames = $br.ReadUInt32()
    $ms.Position = $d + 32
    $addrNames = $br.ReadUInt32()
    $addrOrds = $br.ReadUInt32()
    $baseOrd = 0; $ms.Position = $d + 16 - 4; $baseOrd = $br.ReadUInt32()

    $no = RvaToOff $addrNames
    $oo = RvaToOff $addrOrds
    $result = @{}
    for ($i = 0; $i -lt $numNames; $i++) {
        $ms.Position = $no + $i * 4
        $nrva = $br.ReadUInt32()
        $noff = RvaToOff $nrva
        $ms.Position = $noff
        $name = ''
        while ($true) {
            $b = $br.ReadByte()
            if ($b -eq 0) { break }
            $name += [char]$b
        }
        $ms.Position = $oo + $i * 2
        $ord = $baseOrd + $br.ReadUInt16()
        $result[$name] = $ord
    }
    return $result
}

function Get-ExpectedExports([string]$Arch) {
    # 从 pragma 头 + def 汇总期望导出与序号
    $map = @{}
    $pragma = Join-Path $Root ("src\exports_pragma_{0}.h" -f $Arch)
    foreach ($line in [IO.File]::ReadLines($pragma)) {
        if ($line -match '/EXPORT:([^=,]+)=([^,]+),@(\d+)') {
            $map[$Matches[1]] = [int]$Matches[3]
        }
    }
    $def = Join-Path $Root ("src\exports_{0}.def" -f $Arch)
    foreach ($line in [IO.File]::ReadLines($def)) {
        if ($line -match '^\s*([A-Za-z_][A-Za-z0-9_]*)\s*(=\s*\S+)?\s*@(\d+)') {
            $map[$Matches[1]] = [int]$Matches[3]
        }
    }
    return $map
}

$ref = Get-PeExports -Path $Ref
$proxy = Get-PeExports -Path $Proxy
$expected = Get-ExpectedExports -Arch $Arch

Write-Host ("[INFO] 真实 {0} 导出 {1} 项；代理导出 {2} 项；仓库期望 {3} 项" `
    -f $Arch, $ref.Count, $proxy.Count, $expected.Count)

$fails = 0

# 1) 代理 vs 仓库期望（结构性自检）
$miss = @($expected.Keys | Where-Object { -not $proxy.ContainsKey($_) })
if ($miss.Count -gt 0) {
    $fails++
    Write-Host ('[FAIL] 代理缺少期望导出：{0}' -f (($miss | Select-Object -First 15) -join ', '))
} else {
    Write-Host '[PASS] 代理覆盖了全部期望导出'
}

# 2) 真实 vs 代理（部署可行性）
$onlyRef = @($ref.Keys | Where-Object { -not $proxy.ContainsKey($_) })
$onlyProxy = @($proxy.Keys | Where-Object { -not $ref.ContainsKey($_) })
$mism = @($ref.Keys | Where-Object {
    $proxy.ContainsKey($_) -and $proxy[$_] -ne $ref[$_] })

if ($onlyRef.Count -gt 0) {
    $fails++
    Write-Host ('[FAIL] 真实有而代理缺（会报找不到入口点）：{0}' `
        -f (($onlyRef | Select-Object -First 15) -join ', '))
}
if ($onlyProxy.Count -gt 0) {
    $fails++
    Write-Host ('[FAIL] 代理多余导出：{0}' -f (($onlyProxy | Select-Object -First 15) -join ', '))
}
if ($mism.Count -gt 0) {
    $fails++
    Write-Host ('[FAIL] 序号不一致：{0}' -f (($mism | Select-Object -First 15) -join ', '))
}

if ($fails -eq 0 -and $onlyRef.Count -eq 0 -and $onlyProxy.Count -eq 0 -and $mism.Count -eq 0) {
    Write-Host '[PASS] 导出表与真实 libcef.dll 完全一致，可以部署'
    exit 0
}
Write-Host ('[RESULT] FAIL（{0} 项不通过）' -f $fails)
exit 1
