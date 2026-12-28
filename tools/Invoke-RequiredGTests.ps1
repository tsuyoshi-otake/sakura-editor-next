# Validate the actual identities and outcomes in one execution. A count alone
# cannot detect a missing case replaced by another case, or a skipped test.
[CmdletBinding()]
param(
    [Parameter(Mandatory)]
    [string]$TestBinary,
    [Parameter(Mandatory)]
    [ValidateNotNullOrEmpty()]
    [string[]]$Names
)

$ErrorActionPreference = 'Stop'
$remaining = [System.Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
foreach ($name in $Names) {
    if ($name -cnotmatch '^[A-Za-z0-9_]+\.[A-Za-z0-9_]+$' -or !$remaining.Add($name)) {
        throw "Expected one distinct suite.case name, got '$name'."
    }
}
$resultPath = Join-Path ([IO.Path]::GetTempPath()) ("required-gtest-{0}.xml" -f [Guid]::NewGuid())
try {
    & $TestBinary "--gtest_filter=$($Names -join ':')" "--gtest_output=xml:$resultPath" '--gtest_color=no'
    if ($LASTEXITCODE -ne 0) {
        throw "GoogleTest exited with code $LASTEXITCODE."
    }
    [xml]$results = Get-Content -LiteralPath $resultPath -Raw -Encoding utf8
    foreach ($case in $results.SelectNodes('/testsuites/testsuite/testcase')) {
        $id = "$($case.classname).$($case.name)"
        if (!$remaining.Remove($id)) {
            throw "Unexpected or duplicate test '$id'."
        }
        if ($case.status -cne 'run' -or $case.result -cne 'completed' -or
            $case.SelectSingleNode('failure|skipped|error')) {
            throw "Required test '$id' did not pass."
        }
    }
    if ($remaining.Count -ne 0) {
        throw "Missing required tests: $($remaining -join ', ')"
    }
} finally {
    if (Test-Path -LiteralPath $resultPath) {
        Remove-Item -LiteralPath $resultPath -Force
    }
}
