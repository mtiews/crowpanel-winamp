# Sets up an ESP-IDF shell outside VS Code.
# The stock export.ps1 fails with the EIM tool layout under D:\Espressif\tools.
#
# Usage (dot-source it):  . .\tools\idf-env.ps1
#                         idf.py build flash monitor

$env:ESP_IDF_VERSION     = '6.1'
$env:IDF_PATH            = 'D:\esp\v6.1.1\esp-idf'
$env:IDF_TOOLS_PATH      = 'D:\Espressif\tools'
$env:IDF_PYTHON_ENV_PATH = 'D:\Espressif\tools\python\v6.1.1\venv'

$t = $env:IDF_TOOLS_PATH
$romDir = Get-ChildItem "$t\esp-rom-elfs" -Directory -ErrorAction SilentlyContinue | Select-Object -First 1
if ($romDir) { $env:ESP_ROM_ELF_DIR = "$($romDir.FullName)\" }

$env:PATH = @(
    "$t\python\v6.1.1\venv\Scripts",
    "$t\cmake\4.0.3\bin",
    "$t\ninja\1.12.1",
    "$t\riscv32-esp-elf\esp-15.2.0_20251204\riscv32-esp-elf\bin",
    $env:PATH
) -join ';'

function global:idf.py { & python "$env:IDF_PATH\tools\idf.py" @args }

Write-Host "ESP-IDF $env:ESP_IDF_VERSION environment ready (idf.py available)"
