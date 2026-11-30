#Requires -Version 5.1
# Ordinary host, loopback only. Never evaluate the launcher entry point or load the VM worker.
$ErrorActionPreference = 'Stop'
$file = Join-Path (Split-Path -Parent $PSScriptRoot) 'Start-HvLabSession.ps1'
$tokens = $errors = $null
$ast = [Management.Automation.Language.Parser]::ParseFile($file,[ref]$tokens,[ref]$errors)
if ($errors.Count) { throw ($errors -join "`n") }

# Exercise only the public parameter binder and the entry refusal statement. The
# lane and token classification are local inputs, never a request for elevation.
$guards = @($ast.EndBlock.Statements | Where-Object {
    $_ -is [Management.Automation.Language.IfStatementAst] -and
    $_.Clauses[0].Item1.Extent.Text -match 'PSBoundParameters.*RunOnce'
})
if ($guards.Count -ne 1) { throw 'Expected one one-shot entry guard' }
$entry = [scriptblock]::Create($ast.ParamBlock.Extent.Text + "`n" + $guards[0].Extent.Text + "`n" + '$AdmissionSeconds')
function Assert-ModeRefused($Arguments,[string]$Message) {
    try { $null = & $entry @Arguments } catch {
        if ($Message) {
            if ($_.Exception.Message -cnotlike "*$Message*") { throw }
        } elseif ($_.Exception -isnot [Management.Automation.ParameterBindingException]) { throw }
        return
    }
    throw 'Invalid one-shot arguments were accepted'
}
$vmName = 'HV-SVM-L1-A'; $isAdministrator = $true; $valid = '0123456789abcdef0123456789abcdef'
if ((& $entry -RunOnce $valid) -ne 900 -or (& $entry -RunOnce $valid -AdmissionSeconds 3600) -ne 3600) {
    throw 'Incorrect public admission interval'
}
foreach ($invalid in '',$valid.ToUpperInvariant(),$valid.Substring(1),($valid+"`n")) {
    Assert-ModeRefused @{RunOnce=$invalid} '32 lowercase hexadecimal'
}
foreach ($badLimit in 0,3601) { Assert-ModeRefused @{RunOnce=$valid;AdmissionSeconds=$badLimit} '' }
Assert-ModeRefused @{AdmissionSeconds=1} 'requires RunOnce'
$isAdministrator = $false
Assert-ModeRefused @{RunOnce=$valid} 'already elevated'
$isAdministrator = $true
foreach ($vmName in 'HV-SVM-L1','HV-SVM-L1-B') { Assert-ModeRefused @{RunOnce=$valid} 'only on lane A' }
$definitions = foreach ($name in 'Read-Fixed','Read-Request','Read-Body','Invoke-SessionLoop',
    'New-SessionDescriptor','Open-StageReadiness','Publish-SessionReadiness','Close-SessionPublication') {
    $def = @($ast.EndBlock.Statements | Where-Object {
        $_ -is [Management.Automation.Language.FunctionDefinitionAst] -and $_.Name -ceq $name
    })
    if ($def.Count -ne 1) { throw "Expected one broker definition of $name" }
    $def[0].Extent.Text
}

# A second runspace serves the actual protocol. Substitute only the directory pin and
# batch worker. Count attempts before checking inputs, including attempts that throw.
$server = {
    $ErrorActionPreference = 'Stop'
    $utf8 = [Text.UTF8Encoding]::new($false,$true)
    $root = $fx.Root; $token = $fx.Token
    function Lock-Directory($Path) {
        $fx.Locks.Add($Path)
        if ($Path -cne (Join-Path $root "build\runs\$($fx.Id)")) { throw 'Fixture: unexpected directory pin' }
        return [IO.MemoryStream]::new()
    }
    function Invoke-SessionBatch($Client,$Stream,$Writer,[string]$Id) {
        $fx.Batches.Add($Id)
        if ((Read-Body $Stream 8192) -cne '[]' -or (Read-Body $Stream 32768) -cne '{}') { throw 'Fixture: incorrect bodies' }
        $Writer.WriteLine('ACCEPTED')
        if (!$fx.Release.WaitOne(10000)) { throw 'Fixture: parent failed to release batch' }
        if ($fx.Mode -eq 'ambiguous') { throw 'Fixture: transport failed after ACCEPTED' }
        $Writer.WriteLine("END $($fx.Code)")
        return $fx.Code
    }
    $data = New-SessionDescriptor $fx.Listener.LocalEndpoint.Port $token $false $fx.Id $fx.Stage
    $pub = Publish-SessionReadiness $fx.Stage $fx.Descriptor $data $true
    try {
        $timer = [Diagnostics.Stopwatch]::StartNew()
        [void]$fx.Ready.Set()
        Invoke-SessionLoop -Listener $fx.Listener -RunOnce $fx.Id -AdmissionSeconds $fx.Seconds
    } finally {
        $fx.Elapsed = $timer.ElapsedMilliseconds
        try { Close-SessionPublication $pub } finally { $fx.Listener.Stop() }
    }
}
$source = 'param($fx)' + "`n" + ($definitions -join "`n") + "`n" + $server.ToString()

function Open-Peer {
    $client = [Net.Sockets.TcpClient]::new()
    try {
        if (!$client.ConnectAsync([Net.IPAddress]::Loopback,[int]$active.port).Wait(3000)) { throw 'Fixture: connect timed out' }
        $client.ReceiveTimeout = 4000; $client.SendTimeout = 4000
        return $client
    } catch { $client.Close(); throw }
}
function Send-Header($Client,[string]$Header) {
    $bytes = [Text.Encoding]::ASCII.GetBytes($Header)
    $Client.GetStream().Write($bytes,0,$bytes.Length)
}
function Send-Match($Client) {
    Send-Header $Client "$($active.token) $($fx.Id)`n"
    foreach ($body in '[]','{}') {
        $bytes = [Text.Encoding]::UTF8.GetBytes($body)
        $size = [BitConverter]::GetBytes([Net.IPAddress]::HostToNetworkOrder([int]$bytes.Length))
        $stream = $Client.GetStream(); $stream.Write($size,0,4); $stream.Write($bytes,0,$bytes.Length)
    }
}
function Assert-Rejected([string]$Header) {
    $peer = Open-Peer
    try {
        Send-Header $peer $Header
        $reader = [IO.StreamReader]::new($peer.GetStream())
        try {
            $peer.Client.Shutdown([Net.Sockets.SocketShutdown]::Send)
            $line = $reader.ReadLine()
            if ($line -cnotlike 'ERROR *' -or $null -ne $reader.ReadLine()) { throw 'Expected request refusal and connection close' }
        } finally { $reader.Dispose() }
    } finally { $peer.Close() }
}
function Test-SessionOnce([string]$Mode,[int]$Code,[int]$Seconds) {
    $root = Join-Path ([IO.Path]::GetTempPath()) ('session-once-'+[guid]::NewGuid().ToString('N'))
    $fx = @{
        Root=$root; Stage=(Join-Path $root ([guid]::NewGuid().ToString('N'))); Descriptor=(Join-Path $root 'session.json'); Mode=$Mode; Code=$Code; Seconds=$Seconds
        Id=[guid]::NewGuid().ToString('N'); Token=[guid]::NewGuid().ToString('N')
        Locks=[Collections.Generic.List[string]]::new(); Batches=[Collections.Generic.List[string]]::new()
        Listener=[Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback,0)
        Ready=[Threading.ManualResetEvent]::new($false); Release=[Threading.ManualResetEvent]::new($false)
    }
    $ps = [PowerShell]::Create(); $job = $peer = $retry = $reader = $null
    try {
        [void][IO.Directory]::CreateDirectory($fx.Stage)
        $fx.Listener.Start(4)
        [void]$ps.AddScript($source).AddArgument($fx)
        $job = $ps.BeginInvoke()
        if ([Threading.WaitHandle]::WaitAny(@($fx.Ready,$job.AsyncWaitHandle),5000) -ne 0) { throw "Fixture not published: $($ps.Streams.Error)" }
        $active = [IO.File]::ReadAllText($fx.Descriptor) | ConvertFrom-Json
        if ($active.runOnce -cne $fx.Id -or $active.stage -cne [IO.Path]::GetFileName($fx.Stage)) {
            throw 'Published endpoint cannot be tied to the intended run and its live stage'
        }
        $wrong = "$($active.token) $([guid]::NewGuid().ToString('N'))`n"
        $expectedCalls = 0; $expectedCode = 4
        if ($Mode -eq 'traffic') {
            # Keep sending authenticated unrelated requests right up to retirement. A
            # per-peer reset never expires here. The watchdog only bounds a broken loop.
            $watch = [Diagnostics.Stopwatch]::StartNew(); $refused = 0
            while (!$job.IsCompleted -and $watch.ElapsedMilliseconds -lt 5000) {
                try { Assert-Rejected $wrong; ++$refused } catch {
                    # The listener can retire between connect, write and receiving ERROR.
                    if (!$job.AsyncWaitHandle.WaitOne(500)) { throw }
                    break
                }
            }
            if (!$refused -or !$job.AsyncWaitHandle.WaitOne(500)) { throw 'Unrelated traffic extended admission' }
        } elseif ($Mode -eq 'partial') {
            # Do not finish the header or close the socket. Its normal three-second
            # transport timeout must not outlive this one-second admission window.
            $peer = Open-Peer; Send-Header $peer $active.token
            if (!$job.AsyncWaitHandle.WaitOne(2500)) { throw 'Partial header extended admission' }
        } elseif ($Mode -ne 'idle') {
            if ($Mode -eq 'filter') {
                Assert-Rejected $wrong
                Assert-Rejected "$([guid]::NewGuid().ToString('N')) $($fx.Id)`n"
                Assert-Rejected 'short'
            }
            $peer = Open-Peer; Send-Match $peer
            $reader = [IO.StreamReader]::new($peer.GetStream())
            if ($reader.ReadLine() -cne 'ACCEPTED') { throw "Matching request not admitted: $Mode" }
            # Submit a complete second match while the first handler is still inside
            # the batch boundary. On both END and uncertainty it must remain unserved.
            $retry = Open-Peer; Send-Match $retry
            if ($Mode -eq 'drain' -and $job.AsyncWaitHandle.WaitOne($Seconds * 1000 + 100)) { throw 'Admitted work was cut short' }
            [void]$fx.Release.Set()
            $terminal = $reader.ReadLine()
            if ($Mode -eq 'ambiguous') {
                if ($terminal -cnotlike 'ERROR *') { throw 'Missing ambiguous failure response' }
                $expectedCode = 1
            } else {
                if ($terminal -cne "END $Code") { throw "Incorrect terminal response: $terminal" }
                $expectedCode = $Code
            }
            $expectedCalls = 1
        }
        if (!$job.AsyncWaitHandle.WaitOne(5000)) { throw "Loop did not retire: $Mode" }
        $result = @($ps.EndInvoke($job))
        if ($ps.Streams.Error.Count -or $result.Count -ne 1 -or $result[0] -ne $expectedCode) { throw "Wrong loop result for ${Mode}: '$result' $($ps.Streams.Error)" }
        if ($fx.Locks.Count -ne $expectedCalls -or $fx.Batches.Count -ne $expectedCalls -or
            ($expectedCalls -and $fx.Batches[0] -cne $fx.Id)) { throw "Wrong lock or dispatch count for $Mode" }
        if ([IO.File]::Exists($fx.Descriptor)) { throw "Descriptor survived $Mode" }
        $lease = [IO.File]::Open((Join-Path $fx.Stage 'ready.lease'),'Open','Write','None'); $lease.Dispose()
        if (!$expectedCalls -and $fx.Elapsed -lt $Seconds * 1000) { throw "Premature expiry: $Mode" }
    } finally {
        [void]$fx.Release.Set()
        if ($retry) { $retry.Close() }; if ($peer) { $peer.Close() }; if ($reader) { $reader.Dispose() }
        $fx.Listener.Stop(); $ps.Stop(); $ps.Dispose(); $fx.Ready.Dispose(); $fx.Release.Dispose()
        if ([IO.Directory]::Exists($root)) { [IO.Directory]::Delete($root,$true) }
    }
}
Test-SessionOnce filter 0 10
Test-SessionOnce terminal 1 10
Test-SessionOnce terminal 2 10
Test-SessionOnce drain 3 2
Test-SessionOnce ambiguous 0 10
Test-SessionOnce idle 0 1
Test-SessionOnce traffic 0 1
Test-SessionOnce partial 0 1
'Session one-shot: authenticated filtering, terminal and uncertain retirement, admission deadline and batch drain verified.'
