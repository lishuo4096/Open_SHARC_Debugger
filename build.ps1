# build.ps1 - headless build for Open_SHARC_Debugger (MounRiver GCC12 / riscv-wch-elf)
#
#   .\build.ps1               # build both cores
#   .\build.ps1 -Core V5F     # build V5F only
#
# Output: build_v3f\ / build_v5f\ with .elf .hex .bin .map (IDE obj\ untouched).

param(
    [ValidateSet('V3F', 'V5F', 'ALL')]
    [string]$Core = 'ALL'
)

$ErrorActionPreference = 'Stop'

$root = 'C:\MounRiver\Project\Open_SHARC_Debugger'
$tool = 'C:\MounRiver\MounRiver_Studio2\resources\app\resources\win32\components\WCH\Toolchain\RISC-V Embedded GCC12\bin'
$gcc    = Join-Path $tool 'riscv-wch-elf-gcc.exe'
$objcpy = Join-Path $tool 'riscv-wch-elf-objcopy.exe'
$size   = Join-Path $tool 'riscv-wch-elf-size.exe'

$arch = @('-march=rv32imacxw', '-mabi=ilp32')
$base = @('-msmall-data-limit=8', '-msave-restore', '-fmax-errors=20', '-Os', '-fmessage-length=0', '-fsigned-char', '-ffunction-sections', '-fdata-sections', '-fno-common', '-Wunused', '-Wuninitialized', '-g', '-std=gnu99')

$commonSrc = @('Common\Core\core_riscv.c', 'Common\Debug\debug.c', 'Common\Common\hardware.c', 'Common\Common\dbg_uart.c', 'Common\Common\jtag_spi.c', 'Common\Common\ice2000_proto.c', 'Common\Common\usb_glue.c', 'Common\Common\usb_desc.c', 'Common\Common\usbhs_dev.c')

$periphSrc = @('Common\Peripheral\src\ch32h417_rcc.c', 'Common\Peripheral\src\ch32h417_gpio.c', 'Common\Peripheral\src\ch32h417_spi.c', 'Common\Peripheral\src\ch32h417_usart.c', 'Common\Peripheral\src\ch32h417_flash.c', 'Common\Peripheral\src\ch32h417_pwr.c', 'Common\Peripheral\src\ch32h417_hsem.c')

function Build-One {
    param([string]$c)

    $low     = $c.ToLower()
    $outdir  = Join-Path $root ("build_" + $low)
    $objdir  = Join-Path $outdir 'obj'
    $ld      = Join-Path $root ($c + "\Ld\Link_" + $low + ".ld")
    $startup = Join-Path $root ("Common\Startup\startup_ch32h417_" + $low + ".S")
    $elf     = Join-Path $outdir ("Open_SHARC_Debugger_" + $c + ".elf")

    if (Test-Path $outdir) { Remove-Item $outdir -Recurse -Force }
    New-Item -ItemType Directory -Path $objdir -Force | Out-Null

    $inc = @(
        ('-I"' + $root + '\Common\Debug"'),
        ('-I"' + $root + '\Common\Core"'),
        ('-I"' + $root + '\' + $c + '\User"'),
        ('-I"' + $root + '\Common\Peripheral\inc"'),
        ('-I"' + $root + '\Common\Common"')
    )
    $cflags = $arch + $base + $inc + @('-DCore_' + $c)

    $src = @()
    $src += $commonSrc
    $src += $periphSrc
    $src += ($c + '\User\main.c')
    $src += ($c + '\User\system_ch32h417.c')
    $src += ($c + '\User\ch32h417_it.c')

    $objs = @()
    $i = 0
    foreach ($s in $src) {
        $full = Join-Path $root $s
        if (-not (Test-Path $full)) { Write-Warning ("skip missing " + $s); continue }
        $i++
        $o = Join-Path $objdir (('{0:d3}_' -f $i) + [System.IO.Path]::GetFileNameWithoutExtension($s) + '.o')
        & $gcc @cflags '-c' '-o' $o $full
        if ($LASTEXITCODE -ne 0) { throw ("compile failed: " + $s) }
        $objs += $o
    }

    $so = Join-Path $objdir '000_startup.o'
    & $gcc '-march=rv32imacxw' '-mabi=ilp32' '-c' '-o' $so $startup
    if ($LASTEXITCODE -ne 0) { throw 'compile failed: startup' }
    $objs = @($so) + $objs

    $mapArg = '-Wl,-Map=' + ($elf -replace '\.elf$', '.map')
    & $gcc '-march=rv32imacxw' '-mabi=ilp32' '-T' $ld '-nostartfiles' '-Wl,--gc-sections' '-Wl,--print-memory-usage' $mapArg '-o' $elf @objs '--specs=nano.specs' '--specs=nosys.specs' '-lc' '-lm'
    if ($LASTEXITCODE -ne 0) { throw ("link failed: " + $c) }

    & $objcpy '-O' 'ihex' $elf ($elf -replace '\.elf$', '.hex')
    & $objcpy '-O' 'binary' $elf ($elf -replace '\.elf$', '.bin')
    & $size $elf

    Write-Host ("OK  " + $c + " -> " + $elf) -ForegroundColor Green
}

if ($Core -eq 'ALL' -or $Core -eq 'V3F') { Build-One 'V3F' }
if ($Core -eq 'ALL' -or $Core -eq 'V5F') { Build-One 'V5F' }
