#Requires -Version 5.1
# Host control only. No Hyper-V calls, process launch, enrollment, or policy writes.
# The foreground runner supplies fixed installation paths and retains its A mutex.
$wcHash = '[0-9a-f]{64}'
$wcRun = '[0-9a-f]{32}'
$wcGuid = '[0-9a-f]{8}-(?:[0-9a-f]{4}-){3}[0-9a-f]{12}'
$wcUtc = '[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}Z'
$wcVm = 'af1b9ae6-ff90-4d62-9aab-43cb3794bf97'
$wcKernel = 'Windows kernel starts: a build-identified kernel event from L2 follows the boot loader in the same run, not merely a logo or firmware message.'
$wcInstalled = 'Installed Windows 10 reaches user mode: an L2-local process reports the Windows build and installed system volume after a cold boot, correlated with the standalone L1 run. WinPE or Setup alone does not pass.'
$wcScripts = 'Invoke-WindowsBootCampaign.ps1','WindowsBootCampaign.ps1','HvConsole.ps1'
# Only trial 149's two released lane-A media identities are initial baselines.
# Later rows use the previous row's protected hash-named ISO, never this map.
$wcDvdPins=@{
    loader='d4ae62551bed9d40024fb8572183d88fcc6cc67db3b37a11c7509c4c18710e98'
    return='d4f15d71d3866648983ecb5298afbe69ae50e9a49c1b3e82452d03e40645de0e'
}
# Fixed historical inputs, never enrollment selectors. The only new datum is
# the separately verified custody receipt; its exact digest goes in the plan.
$wcSourceRun='ef9994a8f9974b129a0cb6e24d8be560'
$wcSourcePlan='400eb15e6457c15128d72432856fa4608a421f38d455f48be85545e77090acd9'
$wcSourceBoot='c05e7d4f45846eb45d0698f58b6c54ef143f6152ea92000db21c0fef461de145'
$wcSourceComplete='cc75ae3c626c46eaa0c67d51fb6801de6686dd2cdfa1b815fe4f99ed94748b08'
$wcSourceChild='d3b0fc45-b4ac-4b0b-a461-9bd6f08378c0'
$wcSourceGrant=7389430529L
$wcSourceIssued='2026-12-03T19:16:41Z'
# Exact bytes staged in #297 and its locked 22-node inspection, not values
# selected by the same off.json that asks to be trusted.
$wcCustodyModule='c38d38d8222aabbe456257a90de67c48209a743643a9bf1bb9569ec22f056790'
$wcCustodyInspection='a04da921cf7cc540ffa5edbaadbff84950adb00456f06bb8887efd970b9e2552'
$wcCaller='6069123c509e2ed2a1362f50b15b0814a14a74160e2b19bd8d455b214f5d9cb5'
$wcSavedRgb='ca546b24719478ff7d7a9eab98412569239944c7a7d0614deb297d288a229a4e'
$wcOldIds='ba4788398507645406515acd3fd65052c65fc252da1f366f6a133834c0da7619'
$wcOldTree='64253ed2c28229bfdfab1af9dd9694bb53c358536a270227218a0c24b9b09769'
$wcPost153Reserved='b66353aa81bb4d6ea35ef66833c43db7','661b66db3cd94b6b890778f3a9f171d4','2ba3e10b2354459eac669291c3966dca',
    '48d92b337ade4eeb9fc8ce6e570cbd8f','bb13f669722e46b9b9fe1f259ccb4a08',$wcSourceRun

# Already-spent #301 row; these are historical identities, not selectors or authority.
$wc154Campaign='d629e29b8ef241ce9e3653367ccf7250'
$wc154Run='51b3e55f22a74d97bb48af428e1ca000'
$wc154Child='fb96cd1b-4f79-4fdb-a562-d046f0158f4b'
$wc154Grant=7392186820L
$wc154Issued='2026-12-03T21:02:15Z'
$wc154Plan='78f481a168565dfccb25d66326bb30169533c2371313d8f55b939e3c452e4643'
$wc154Manifest='5e63044a5ba91d5a877895afd56f5ce013adf38781d22d69191675278a1c0fa8'
$wc154Intent='518aeadfdc57f6028c119cc4f9045150fed63833f998c2c4ac395bd6c9e8d558'
$wc154Boot='e5eb95c4af19893954c7ba41b9a03187a67edd6576ca960a52377c1149446bc7'
$wc154Complete='7df393ee8c7c04fa342f92a266efaad957b8c58ec6b54f62449a35f6efc1052a'
$wc154Ids='22371bc56703555ab0e29b24f77d6daa14a09dd74678f69f92d855a368e5ce52'
$wc154Tree='172930ef45800f832435b53d35ac83a2fb053551da5e4941aa421a87c4a2d486'
$wc154Module='84be49614430ffab0bfb62619fe4e59fc7f63ef0f338c47a73cd874697d903ce'
$wc154Inspection='710cf4ea95b7219a716a3938f086dcc54a0131b5d37c35dc49672d27a176698c'
$wc154Live='306c29ce8de86aa7df3ef8ad7116126d8cd6442d78a48d8d6cc3cfb8ddf5392a'
$wc154Saved='3043f2c46eb67d5e7806be4f29e4252dcd45b72a6bddf04cb09854cbe62d357c'
$wcDevice='06272053c598cf359b86e36208fa206dc07d2e02829bd259ccb4d254bb3d73d6'
$wcPost155='windows-10-l2-post155-campaign-v1'
$wc155Run='2ef7a3337cac0ba2fad458d33150724c'
$wc155Campaign='dc1a45fac6f6940cfc6e05ebbb10da7d'
$wc155Grant=7417236500L
$wc155Child='1fe1ebba-e245-4e6f-bf23-bc9c1e4786d9'
$wc155Ids='9cac51bbc374885346a66d61f5faf5210001cd2d34350f076dca82e0d5baefe4'
$wc155Plan='00791aa945a7384e5a1373b2123006caf656f81923e7660041ea1dc42f470f73'
$wc155Boot='fda549ec8c45c880f0a57993f5b34f0990ed775b4bcfa0f9d4e2aa15ccaa7bf0'
$wc155Complete='ef3c44f14d75f9334f44b0b3ba86ce31a1e43b8dc3b539231ea52c44e102cfb9'

function Get-Post155Root { return Join-Path ([Environment]::GetFolderPath('ProgramFiles')) 'HvWindowsBootCampaign-A-Post155' }

function Get-Post153Roots {
    $pf=[Environment]::GetFolderPath('ProgramFiles')
    return @{Source=(Join-Path $pf 'HvWindowsBootCampaign-A'); Custody=(Join-Path $pf 'HvWindowsBootCustody-A-153'); Next=(Join-Path $pf 'HvWindowsBootCampaign-A-Post153')}
}

function Get-Post154Roots {
    $pf=[Environment]::GetFolderPath('ProgramFiles')
    return @{Source=(Join-Path $pf 'HvWindowsBootCampaign-A-Post153'); Custody=(Join-Path $pf 'HvWindowsBootCustody-A-154'); Next=(Join-Path $pf 'HvWindowsBootCampaign-A-Post154')}
}

function Get-WindowsCampaignLineHash([string[]]$Lines) {
    $h=[Security.Cryptography.SHA256]::Create()
    try { return [BitConverter]::ToString($h.ComputeHash([Text.Encoding]::ASCII.GetBytes(($Lines -join "`n")+"`n"))).Replace('-','').ToLowerInvariant() }
    finally { $h.Dispose() }
}

function Assert-WindowsCampaignPlainPath([string]$Path) {
    if ($Path -cnotmatch '\A[A-Za-z]:\\' -or [IO.Path]::GetFullPath($Path) -cne $Path) { throw 'Expected a canonical local campaign path.' }
    for ($p=$Path; $p; $p=[IO.Path]::GetDirectoryName($p)) {
        if ([IO.File]::GetAttributes($p) -band [IO.FileAttributes]::ReparsePoint) { throw 'Reparse points are not campaign inputs.' }
    }
}

function Assert-WindowsCampaignProtection([string]$Path,[string]$Root) {
    Assert-WindowsCampaignPlainPath $Path
    if ($Path -ine $Root -and !$Path.StartsWith($Root+'\',[StringComparison]::OrdinalIgnoreCase)) { throw 'Not in protected campaign root.' }
    $trusted='S-1-5-18','S-1-5-32-544'
    $read=[int][Security.AccessControl.FileSystemRights]'ReadAndExecute,Synchronize'
    for ($p=$Path; ; $p=[IO.Path]::GetDirectoryName($p)) {
        $acl=Get-Acl -LiteralPath $p -ErrorAction Stop
        if ($acl.GetOwner([Security.Principal.SecurityIdentifier]).Value -notin $trusted) { throw 'Campaign records must be owned by Administrators or SYSTEM.' }
        $inherit=$false
        $rules=@($acl.GetAccessRules($true,$true,[Security.Principal.SecurityIdentifier]))
        if (!$rules.Count) { throw 'Empty campaign ACL.' }
        foreach ($rule in $rules) {
            if ($rule.AccessControlType -ne 'Allow') { throw 'Unexpected campaign ACL.' }
            if ($rule.IdentityReference.Value -notin $trusted) {
                if ([int]$rule.FileSystemRights -band (-bnot $read)) { throw 'Untrusted campaign writer.' }
            } elseif ($rule.InheritanceFlags -band [Security.AccessControl.InheritanceFlags]::ObjectInherit) { $inherit=$true }
        }
        if ($p -ieq $Root) {
            if (!$acl.AreAccessRulesProtected -or !$inherit) { throw 'Campaign root requires protected inheritable ACL.' }; break
        }
    }
}

function Open-WindowsCampaignFile([string]$Path,[switch]$WriterMutex) {
    Assert-WindowsCampaignPlainPath $Path
    if (!('HvWindowsCampaignInput' -as [type])) {
        Add-Type -ErrorAction Stop -TypeDefinition @'
using System;
using System.IO;
using System.Text;
using System.ComponentModel;
using System.Runtime.InteropServices;
using Microsoft.Win32.SafeHandles;
public static class HvWindowsCampaignInput {
    [StructLayout(LayoutKind.Sequential)] struct Info {
        public FileAttributes Attributes;
        public System.Runtime.InteropServices.ComTypes.FILETIME Created,Accessed,Written;
        public uint Serial,SizeHigh,SizeLow,Links,IndexHigh,IndexLow;
    }
    [DllImport("kernel32.dll",CharSet=CharSet.Unicode,ExactSpelling=true,SetLastError=true)]
    static extern SafeFileHandle CreateFileW(string path,uint access,FileShare share,IntPtr sa,FileMode mode,uint flags,IntPtr template);
    [DllImport("kernel32.dll",SetLastError=true)] static extern bool GetFileInformationByHandle(SafeFileHandle h,out Info i);
    [DllImport("kernel32.dll")] static extern uint GetFileType(SafeFileHandle h);
    [DllImport("kernel32.dll",SetLastError=true)] static extern bool LockFile(SafeFileHandle h,uint offsetLow,uint offsetHigh,uint lengthLow,uint lengthHigh);
    [DllImport("kernel32.dll",CharSet=CharSet.Unicode,ExactSpelling=true,SetLastError=true)]
    static extern uint GetFinalPathNameByHandleW(SafeFileHandle h,StringBuilder s,uint size,uint flags);
    public static FileStream Open(string path,bool writerMutex) {
        // The STOP producer must still be able to open a+b and wait on byte zero.
        // Never share delete, open for write, or create the permanent lock file.
        var share=writerMutex ? FileShare.ReadWrite : FileShare.Read;
        var h=CreateFileW(path,0x80000000,share,IntPtr.Zero,FileMode.Open,0x00200000,IntPtr.Zero);
        try {
            if(h.IsInvalid) throw new Win32Exception(Marshal.GetLastWin32Error());
            Info i; if(!GetFileInformationByHandle(h,out i)) throw new Win32Exception(Marshal.GetLastWin32Error());
            string expected=@"\\?\"+path; var s=new StringBuilder(expected.Length+1);
            if(GetFileType(h)!=1 || i.Links!=1 || (i.Attributes&(FileAttributes.Directory|FileAttributes.ReparsePoint))!=0 ||
               GetFinalPathNameByHandleW(h,s,(uint)s.Capacity,0)!=expected.Length || !String.Equals(s.ToString(),expected,StringComparison.OrdinalIgnoreCase))
                throw new IOException("Not a single-link local campaign file at its canonical name.");
            // Win32 LockFile is exclusive and nonblocking, including beyond EOF.
            if(writerMutex && !LockFile(h,0,0,1,0))
                throw new IOException("Cannot acquire the campaign STOP writer mutex.",new Win32Exception(Marshal.GetLastWin32Error()));
            return new FileStream(h,FileAccess.Read);
        } catch { h.Dispose(); throw; }
    }
}
'@
    }
    return [HvWindowsCampaignInput]::Open($Path,$WriterMutex.IsPresent)
}

function Get-WindowsCampaignFile([string]$Path,[string]$ProtectedRoot,[switch]$Text) {
    if ($ProtectedRoot) { Assert-WindowsCampaignProtection $Path $ProtectedRoot }
    $f=Open-WindowsCampaignFile $Path
    try {
        $limit=if (!$Text -and [IO.Path]::GetExtension($Path) -ceq '.png') { 16MB } else { 1MB }
        if ($f.Length -gt $limit) { throw 'Oversized campaign record.' }
        $sha=[Security.Cryptography.SHA256]::Create()
        try { $digest=[BitConverter]::ToString($sha.ComputeHash($f)).Replace('-','').ToLowerInvariant() } finally { $sha.Dispose() }
        $record=@{Hash=$digest; Length=$f.Length}
        if ($Text) {
            $f.Position=0
            $reader=[IO.StreamReader]::new($f,[Text.UTF8Encoding]::new($false,$true),$false,4096,$true)
            try { $record.Text=$reader.ReadToEnd() } finally { $reader.Dispose() }
        }
        return $record
    } finally { $f.Dispose() }
}

function ConvertTo-WindowsCampaignTime([string]$Value) {
    return [datetimeoffset]::ParseExact($Value,"yyyy-MM-dd'T'HH:mm:ss'Z'",[Globalization.CultureInfo]::InvariantCulture,[Globalization.DateTimeStyles]::AssumeUniversal)
}

function Get-WindowsCampaignPlan([string]$Path) {
    $file=Get-WindowsCampaignFile -Path $Path -Text
    if ($file.Length -gt 16384) { throw 'Oversized campaign plan.' }
    $next=$file.Text.StartsWith("windows-10-l2-post153-v3`n",[StringComparison]::Ordinal)
    $device=$file.Text.StartsWith("windows-10-l2-post154-v4`n",[StringComparison]::Ordinal)
    $offline=$file.Text.StartsWith("$wcPost155`n",[StringComparison]::Ordinal)
    $version=if ($offline) { $wcPost155 } elseif ($device) { 'windows-10-l2-post154-v4' } elseif ($next) { 'windows-10-l2-post153-v3' } else { 'windows-10-l2-campaign-v2' }
    $profile=if ($offline) { 'protected-155' } elseif ($device) { 'protected-154' } elseif ($next) { 'protected-153' } else { 'loader|return' }
    $header="\A$version\ncampaign=($wcRun)\nbench=A\nvm=HV-SVM-L1-A:($wcVm)\nexpires=($wcUtc)\nmanifest=($wcHash)\npolicy=($wcHash)\nparent=($wcGuid)\nids=($wcGuid(?:,$wcGuid){0,63})\ndvd=($profile) ($wcHash)\n"
    if ($next -or $device) { $header+="off=(?<off>$wcHash)\n" }
    $line="row=([1-9][0-9]{2,8}) ($wcRun) (219 W04|263 W05) ($wcHash)\n"
    $m=[regex]::Match($file.Text,$header+"((?:$line){1,4})\z")
    if (!$m.Success) { throw 'Invalid bounded campaign plan. Expected canonical LF records and 1..4 rows.' }
    $p=@{Campaign=$m.Groups[1].Value; VmId=$wcVm; Expires=$m.Groups[3].Value; ManifestSha256=$m.Groups[4].Value; PolicySha256=$m.Groups[5].Value; PlanSha256=$file.Hash; MaxAttempts=4}
    $p.Post153=$next; $p.Post154=$device; $p.Post155=$offline
    $p.Scope=if ($offline) { 'bounded-post-155' } elseif ($device) { 'one-post-154-source-device' } elseif ($next) { 'one-post-153-caller' } else { 'bounded-post-149' }
    $p.Expiry=ConvertTo-WindowsCampaignTime $p.Expires
    $ids=$m.Groups[7].Value.Split(','); $parent=$m.Groups[6].Value; $dvdProfile=$m.Groups[8].Value; $dvd=$m.Groups[9].Value
    for ($i=0;$i -lt $ids.Length;$i++) {
        if ($ids[$i] -eq [guid]::Empty.ToString() -or ($i -gt 0 -and [string]::CompareOrdinal($ids[$i-1],$ids[$i]) -ge 0)) { throw 'Expected unique sorted nonzero checkpoint IDs.' }
    }
    if ($parent -cnotin $ids) { throw 'Cold parent not in released inventory.' }
    if ($offline) {
        if ($dvd -cne $wcDevice -or $parent -cne $wc155Child -or $ids.Length -ne 26 -or (Get-WindowsCampaignLineHash $ids) -cne $wc155Ids) { throw 'Expected retained running 155 terminal, DVD and all 26 original checkpoint IDs.' }
        $path=Join-Path (Get-Post154Roots).Next "media\$dvd.iso"
    } elseif ($device) {
        $old=@($ids | Where-Object { $_ -cne $parent })
        if ($dvd -cne $wcCaller -or $ids.Length -ne 25 -or $wc154Child -cnotin $old -or (Get-WindowsCampaignLineHash $old) -cne $wc154Ids) { throw 'Wrong prior 24 IDs or protected caller media.' }
        $p.Off=$m.Groups['off'].Value; $p.MaxAttempts=1
        $path=Join-Path (Get-Post154Roots).Source "media\$dvd.iso"
    } elseif ($next) {
        $old=@($ids | Where-Object { $_ -cne $parent -and $_ -cne $wcSourceChild })
        if ($dvd -cne $wcDvdPins.return -or $ids.Length -ne 23 -or $old.Count -ne 21 -or (Get-WindowsCampaignLineHash $old) -cne $wcOldIds) { throw 'Wrong historical IDs or protected return media.' }
        $p.Off=$m.Groups['off'].Value; $p.MaxAttempts=1
        $path=Join-Path (Get-Post153Roots).Source "media\$dvd.iso"
    } else {
        if ($dvd -cne $wcDvdPins[$dvdProfile]) { throw 'Wrong released DVD pin for the selected baseline profile.' }
        $path="C:\Users\Loki\projects\hv-lane-a\lab\media\hv-l1-w04-${dvdProfile}-$($dvd.ToUpperInvariant()).iso"
    }
    $p.Baseline=@{parent=$parent;ids=$ids;dvdProfile=$dvdProfile;dvdSha256=$dvd;dvdPath=$path}
    if ($next) { $p.Baseline.savedParent=$wcSourceChild }
    if ($device) { $p.Baseline.savedParent=$wc154Child }
    $p.Rows=@(); $last=149; $seenRuns=@{}; $seenMedia=@{$dvd=$true}; $sawW05=$false
    foreach ($spent in '1f0eceeb4492541ab6a0b8bc6b49bd17','2f7673deb7ef55c7bdab6cb772c3272c','e7e42cda4d7a4a81b2b1e765c8c5f1b0') { $seenRuns.Add($spent,$true) }
    if ($next -or $device -or $offline) {
        foreach ($reserved in $wcPost153Reserved) { $seenRuns.Add($reserved,$true) }
        if ($device -or $offline) {
            foreach ($id in $wc154Run,$wc154Campaign,('0'*32),'6ca10447936e52d8a8ff4f7ba4ac5c58','3a77382b28295313ba55d492d971ed8f') { $seenRuns.Add($id,$true) }
        }
        if ($offline) {
            foreach ($id in $wc155Run,$wc155Campaign) { $seenRuns.Add($id,$true) }
            foreach ($pin in $wcDvdPins.loader,$wcDvdPins.return,$wcCaller) { $seenMedia.Add($pin,$true) }
        }
        if ($seenRuns.ContainsKey($p.Campaign)) { throw 'Campaign identity already allocated.' }
        $seenRuns.Add($p.Campaign,$true); $last=if ($offline) { 155 } elseif ($device) { 154 } else { 153 }
    }
    foreach ($r in [regex]::Matches($m.Groups[10].Value,$line)) {
        $trial=[int]$r.Groups[1].Value; $run=$r.Groups[2].Value; $issue,$gate=$r.Groups[3].Value.Split(' '); $sha=$r.Groups[4].Value
        if ($next -and ($p.Rows.Count -ne 0 -or $issue -cne '219' -or $gate -cne 'W04' -or $sha -cne $wcCaller)) { throw 'Only one post-153 #219/W04 caller is eligible.' }
        if ($device -and ($p.Rows.Count -ne 0 -or $issue -cne '219' -or $gate -cne 'W04' -or $sha -cne $wcDevice)) { throw 'Only one post-154 #219/W04 source-device image is eligible.' }
        if ($trial -le $last -or $seenRuns.ContainsKey($run) -or $seenMedia.ContainsKey($sha) -or ($gate -ceq 'W04' -and $sawW05) -or (!$p.Rows.Count -and $gate -cne 'W04')) { throw 'Trials must increase above 149, with unique run/media and W04 before W05.' }
        $seenRuns.Add($run,$true); $seenMedia.Add($sha,$true); $last=$trial; $sawW05=$gate -ceq 'W05'
        $p.Rows+=@{trial=$trial;run=$run;issue=[int]$issue;gate=$gate;sha256=$sha;iso="$sha.iso"}
    }
    $p.OwnerText="AUTHORIZE WINDOWS-10-L2 CAMPAIGN v2: ledger=13 campaign=$($p.Campaign) bench=A vm=HV-SVM-L1-A:$wcVm plan=$($p.PlanSha256) manifest=$($p.ManifestSha256) policy=$($p.PolicySha256) dvd=$dvdProfile $dvd expires=$($p.Expires) max-attempts=4; only the listed post-149 cold boots, 219/W04 before 263/W05; B held, STOP veto, no retries. DONE only on reviewed same-run installed L2 process build and volume."
    if ($next) {
        $r=$p.Rows[0]
        $p.OwnerText="AUTHORIZE WINDOWS-10-L2 POST153 v3: ledger=13 bench=A vm=HV-SVM-L1-A:$wcVm campaign=$($p.Campaign) plan=$($p.PlanSha256) manifest=$($p.ManifestSha256) policy=$($p.PolicySha256) expires=$($p.Expires) source-plan=$wcSourcePlan spent-grant=$wcSourceGrant boot=$wcSourceBoot off=$($p.Off) saved=$parent retained=$dvd; one cold row trial=$($r.trial) run=$($r.run) issue=219 gate=W04 caller=$wcCaller commit=fc6d364f2f6d1aa84856bf852cecbee88bd7fb5e; B held, STOP veto, no retries, no W05. Host boot is not guest evidence."
    }
    if ($device) {
        $r=$p.Rows[0]
        $p.OwnerText="AUTHORIZE WINDOWS-10-L2 POST154 v4: ledger=13 bench=A vm=HV-SVM-L1-A:$wcVm campaign=$($p.Campaign) plan=$($p.PlanSha256) manifest=$($p.ManifestSha256) policy=$($p.PolicySha256) expires=$($p.Expires) source-plan=$wc154Plan spent-grant=$wc154Grant boot=$wc154Boot off=$($p.Off) saved=$parent retained=$dvd; one cold row trial=$($r.trial) run=$($r.run) issue=219 gate=W04 source-device=$wcDevice commit=dab3a4afcda04973ad8085a3eefbae31da9eec2f; B held, STOP veto, no retries, no W05. Host boot is not guest evidence."
    }
    if ($offline) {
        $p.MaxAttempts=$p.Rows.Count
        $p.OwnerText="AUTHORIZE WINDOWS-10-L2 POST155 CAMPAIGN v1: ledger=13 bench=A vm=HV-SVM-L1-A:$wcVm campaign=$($p.Campaign) plan=$($p.PlanSha256) manifest=$($p.ManifestSha256) policy=$($p.PolicySha256) expires=$($p.Expires) rows=$($p.Rows.Count); preserve running 155 once (source-plan=$wc155Plan boot=$wc155Boot complete=$wc155Complete parent=$parent dvd=$dvd): one Standard checkpoint, verify Saved frame then TurnOff once and independently verify Off; only the listed ordered cold boots and pinned media. Activate once online; use this grant offline, revoke by local STOP or closing the board. B held, no retries or forced shutdown of later rows. Continue only after reviewed same-run W04 kernel and orderly Off; DONE only on reviewed W05 installed build and volume."
    }
    return $p
}

function Assert-WindowsCampaignBoard($C,[string]$Text) {
    # This board needs only plain ASCII string keys/values, booleans and objects.
    # Reject ambiguous duplicate/case-alias keys BEFORE WinPS ConvertFrom-Json folds them.
    if ($Text -cnotmatch '\A(?:[\s{},:]|true|false|"[ !#-\[\]-~]*")+\z') { throw 'Unsupported policy syntax.' }
    $objects=[Collections.Stack]::new()
    foreach ($t in [regex]::Matches($Text,'"[^"]*"\s*:|"[^"]*"|[{}]')) {
        if ($t.Value -ceq '{') { $objects.Push(@{}); continue }
        if ($t.Value -ceq '}') { if (!$objects.Count) { throw 'Invalid policy nesting.' }; $null=$objects.Pop(); continue }
        if ($t.Value.EndsWith(':')) {
            $name=$t.Value.Substring(1,$t.Value.LastIndexOf('"')-1)
            if (!$objects.Count -or $objects.Peek().ContainsKey($name)) { throw 'Duplicate policy field.' }; $objects.Peek().Add($name,$true)
        }
    }
    $b=ConvertFrom-Json -InputObject $Text -ErrorAction Stop
    if ($b.milestone -cne 'windows-10-l2' -or $b.benches.A.held -isnot [bool] -or $b.benches.A.held -or
        $b.benches.B.held -isnot [bool] -or !$b.benches.B.held -or @($b.benches.PSObject.Properties).Count -ne 2 -or
        $b.benches.B.release -isnot [string] -or !$b.benches.B.release.Trim() -or $b.benches.A.release -cne "windows-10-l2 campaign=$($C.Campaign) bench=A $($C.Scope)" -or
        $b.gates.W04 -cne $wcKernel -or $b.gates.W05 -cne $wcInstalled -or $b.admissions -isnot [pscustomobject]) { throw 'Campaign board missing exact A release, B hold, or Windows gates.' }
    $want=@{'219'=@('W04',$wcKernel)}
    if ('W05' -cin $C.Rows.gate) { $want.Add('263',@('W05',$wcInstalled)) }
    if (@($b.admissions.PSObject.Properties).Count -ne $want.Count) { throw 'Unexpected campaign admissions.' }
    foreach ($key in $want.Keys) {
        $a=$b.admissions.$key
        if ($a -isnot [pscustomobject] -or @($a.PSObject.Properties).Count -ne 2 -or $a.gate -cne $want[$key][0] -or $a.observation -cne $want[$key][1]) { throw 'Missing exact Windows gate/observation admission.' }
    }
}

function Read-WindowsCampaignOwnerComment([long]$Id) {
    # Never search/enroll; anonymous GET of exactly the explicitly installed selector.
    return Invoke-RestMethod -UseBasicParsing -UseDefaultCredentials:$false -Method Get -MaximumRedirection 0 -TimeoutSec 10 -ErrorAction Stop -Uri "https://api.github.com/repos/kuro1337WStuff/hv/issues/comments/$Id" -Headers @{'User-Agent'='HvWindowsBootCampaign-v1';'Cache-Control'='no-cache'}
}

function Get-WindowsLedgerIssueTime([long]$Id,[string]$Body,$Comment) {
    if ($id -le 7290059031L -or [string]$Comment.id -cne [string]$id -or $Comment.user.login -cne 'kuro1337WStuff' -or $Comment.author_association -cne 'OWNER' -or
        $Comment.issue_url -cne 'https://api.github.com/repos/kuro1337WStuff/hv/issues/13' -or $Comment.html_url -cne "https://github.com/kuro1337WStuff/hv/issues/13#issuecomment-$id" -or
        $Comment.body -isnot [string] -or ![string]::Equals($Comment.body,$Body,[StringComparison]::Ordinal) -or $Comment.created_at -isnot [string] -or $Comment.created_at -cne $Comment.updated_at) { throw 'No separate unedited campaign owner decision on #13.' }
    return ConvertTo-WindowsCampaignTime $Comment.created_at
}

function Assert-WindowsCampaignGrant($C,$Comment,[datetimeoffset]$Now) {
    if ($C['Post153'] -and $C.GrantId -le $wcSourceGrant) { throw 'The spent 153 grant cannot authorize a successor.' }
    if ($C['Post154'] -and $C.GrantId -le $wc154Grant) { throw 'The spent 154 grant cannot authorize a successor.' }
    if ($C['Post155'] -and $C.GrantId -le $wc155Grant) { throw 'Spent grants cannot activate a new campaign.' }
    $issued=Get-WindowsLedgerIssueTime $C.GrantId $C.OwnerText $Comment
    if ($Now -lt $issued -or $Now -ge $C.Expiry -or $C.Expiry -gt $issued.AddHours(15)) { throw 'Campaign grant expired, not yet issued, or longer than 15 hours.' }
    return $issued
}

function Assert-WindowsCampaignNoStop([string]$Dir,[switch]$OperationsRoot) {
    Assert-WindowsCampaignPlainPath $Dir
    # Only Open/Live's fixed operations-root scan participates in manager.py's
    # permanent, never-rotated byte-zero mutex. All other directories stay strict.
    $guard=$null; $mutexPath=$null
    try {
        if ($OperationsRoot) {
            $leaf='stop-writer.lock'
            $matchesAtRoot=[IO.Directory]::GetFileSystemEntries($Dir,$leaf)
            if ($matchesAtRoot.Length) {
                $mutexPath=[IO.Path]::Combine($Dir,$leaf)
                if ($matchesAtRoot.Length -ne 1 -or ![string]::Equals($matchesAtRoot[0],$mutexPath,[StringComparison]::Ordinal)) {
                    throw 'Ambiguous campaign STOP writer name.'
                }
                $guard=Open-WindowsCampaignFile $mutexPath -WriterMutex
                if ($guard.Length -ne 0) { throw 'Nonempty campaign STOP writer file.' }
            }
        }
        # Enumerate AFTER taking the byte: a producer that finished first may
        # already have published STOP. If a mutex appears after an absent lookup,
        # it has not been checked or locked and falls through to the normal veto.
        $sawMutex=$false
        foreach ($entry in [IO.Directory]::EnumerateFileSystemEntries($Dir)) {
            if ($null -ne $guard -and [string]::Equals($entry,$mutexPath,[StringComparison]::Ordinal)) { $sawMutex=$true; continue }
            if ([IO.Path]::GetFileName($entry) -imatch '(?:\A|[.-])(?:STOP|REVOKED)(?:\z|[.-])') { throw 'Campaign STOP or revocation is present.' }
        }
        if ($null -ne $guard -and !$sawMutex) { throw 'Campaign STOP writer entry changed during the scan.' }
    } finally {
        # A sample, not a lease: never hold a STOP publisher out during grant
        # lookup or a machine action. Existing live boundaries must sample again.
        if ($null -ne $guard) { try { $guard.Unlock(0,1) } finally { $guard.Dispose() } }
    }
}

function Assert-WindowsCampaignLive($C) {
    $now=[datetimeoffset]::UtcNow
    if ($now -lt $C.Issued -or $now -ge $C.Expiry -or $C.Clock.Elapsed -ge $C.Remaining) { throw 'Campaign lease is not current.' }
    if ($C['Post155'] -and $C['AncestorVetoDirs']) {
        foreach ($dir in $C.AncestorVetoDirs) { Assert-WindowsCampaignNoStop $dir }
    }
    if ($C['Post153'] -or $C['Post154']) {
        Assert-WindowsCampaignNoStop $C.Source
        Assert-WindowsCampaignNoStop (Join-Path $C.Source 'media')
        Assert-WindowsCampaignNoStop $C.Custody
    }
    if ($C['Post154']) {
        foreach ($dir in $C.AncestorVetoDirs) { Assert-WindowsCampaignNoStop $dir }
    }
    Assert-WindowsCampaignNoStop $C.Root
    Assert-WindowsCampaignNoStop $C.StopRoot -OperationsRoot
    if ([IO.Directory]::GetFileSystemEntries($C.Root,'media').Length) { Assert-WindowsCampaignNoStop (Join-Path $C.Root 'media') }
    if ([IO.Directory]::GetFileSystemEntries($C.StopRoot,'evidence').Length) {
        $evidence=Join-Path $C.StopRoot 'evidence'; Assert-WindowsCampaignNoStop $evidence
        if ($C['Post155']) {
            foreach ($trial in '153','154','155') {
                $dir=$evidence
                $parts=if ($trial -ceq '155') { $trial,'v4-build','package','media' } else { $trial,'package','media' }
                foreach ($part in $parts) {
                    if (![IO.Directory]::GetFileSystemEntries($dir,$part).Length) { break }
                    $dir=Join-Path $dir $part; Assert-WindowsCampaignNoStop $dir
                }
            }
        }
        if (($C['Post153'] -or $C['Post154']) -and [IO.Directory]::GetFileSystemEntries($evidence,'153').Length) { Assert-WindowsCampaignNoStop (Join-Path $evidence '153') }
        if ($C['Post154']) {
            $dir=$evidence
            foreach ($part in '154','package','media') {
                if (![IO.Directory]::GetFileSystemEntries($dir,$part).Length) { break }
                $dir=Join-Path $dir $part; Assert-WindowsCampaignNoStop $dir
            }
        }
        foreach ($r in $C.Rows) {
            if ([IO.Directory]::GetFileSystemEntries($evidence,[string]$r.trial).Length) { Assert-WindowsCampaignNoStop (Join-Path $evidence ([string]$r.trial)) }
        }
    }
    foreach ($path in $C.Pins.Keys) {
        $protected=if ($path -ieq $C.PolicyPath) { $null } else { $C.Root }
        $file=Get-WindowsCampaignFile -Path $path -ProtectedRoot $protected
        if ($file.Hash -cne $C.Pins[$path]) { throw 'Campaign authority or accepted evidence bytes changed.' }
    }
}

function Open-WindowsBootCampaign([string]$Root,[string]$PolicyPath,[string]$StopRoot,[string]$PlanSha256,[string]$VmId,$SourceHandles,[switch]$Activate) {
    if ($VmId -cne $wcVm -or $PlanSha256 -cnotmatch "\A$wcHash\z" -or $PolicyPath -ine (Join-Path $StopRoot 'windows_l2.json')) { throw 'Invalid campaign selection, bench, or board path.' }
    Assert-WindowsCampaignProtection $Root $Root
    Assert-WindowsCampaignNoStop $Root; Assert-WindowsCampaignNoStop $StopRoot -OperationsRoot
    $plan=Join-Path $Root 'campaign.plan'; Assert-WindowsCampaignProtection $plan $Root
    $c=Get-WindowsCampaignPlan $plan
    if ($c.PlanSha256 -cne $PlanSha256) { throw 'Not the selected campaign bytes.' }
    if (($c.Post155 -and $Root -cne (Get-Post155Root)) -or (!$c.Post155 -and ($Root -ieq (Get-Post155Root) -or $Activate))) { throw 'Activation is confined to the new post-155 campaign installation.' }
    $r153=Get-Post153Roots; $r154=Get-Post154Roots
    if (($c.Post153 -and $Root -cne $r153.Next) -or (!$c.Post153 -and $Root -ieq $r153.Next) -or
        ($c.Post154 -and $Root -cne $r154.Next) -or (!$c.Post154 -and $Root -ieq $r154.Next)) { throw 'Plan version is not eligible at this installation root.' }
    $c.Root=$Root; $c.StopRoot=$StopRoot; $c.PolicyPath=$PolicyPath; $c.Pins=@{}; $c.ActiveRun=$null
    $c.Pins.Add($plan,$PlanSha256); $c.Pins.Add($PolicyPath,$c.PolicySha256)
    $board=Get-WindowsCampaignFile -Path $PolicyPath -Text
    if ($board.Hash -cne $c.PolicySha256) { throw 'Not the selected board bytes.' }; Assert-WindowsCampaignBoard $c $board.Text
    Add-WindowsCampaignManifestPins $c
    $selector=Join-Path $Root 'grant.id'; $grant=Get-WindowsCampaignFile $selector $Root -Text
    if ($grant.Text -cnotmatch '\A[1-9][0-9]{0,18}\z' -or [long]$grant.Text -le 7290059031L) { throw 'A distinct explicitly installed post-149 grant selector is required.' }
    $c.GrantId=[long]$grant.Text; $c.Pins.Add($selector,$grant.Hash)
    if ($c.Post153) {
        if ($null -eq $SourceHandles -or $c.GrantId -le $wcSourceGrant) { throw 'Missing protected successor lease or fresh grant.' }
        $c.Source=$r153.Source; $c.Custody=$r153.Custody
        Assert-Post153History $c $SourceHandles
    }
    if ($c.Post154) {
        if ($null -eq $SourceHandles -or $c.GrantId -le $wc154Grant) { throw 'Missing protected successor lease or fresh grant.' }
        $c.Source=$r154.Source; $c.Custody=$r154.Custody
        Assert-Post154History $c $SourceHandles
    }
    if ($c.Post155) {
        if ($c.GrantId -le $wc155Grant) { throw 'Missing fresh campaign grant.' }
        $c.Source=$r154.Next
        Assert-Post155Source $c $SourceHandles
    }
    $now=[datetimeoffset]::UtcNow; $c.Clock=[Diagnostics.Stopwatch]::StartNew(); $c.Remaining=$c.Expiry-$now
    if ($c.Post155) {
        Open-Post155Activation $c -Activate:$Activate
    } else {
        # Legacy plans have no offline authority; never retrofit a snapshot or
        # reinterpret an earlier owner decision as consent to terminal custody.
        $c.Issued=Assert-WindowsCampaignGrant $c (Read-WindowsCampaignOwnerComment $c.GrantId) $now
    }
    if ($c.Post153 -and $c.Issued -lt $c.VerifiedOff) { throw 'Boot owner decision predates verified custody.' }
    if ($c.Post154 -and $c.Issued -le $c.VerifiedOff) { throw 'Boot owner decision must be after verified 154 custody.' }
    Assert-WindowsCampaignLive $c
    return $c
}

# This is an attestation by the protected activating process, not a new owner
# decision. A plan, grant.id, proposed board or user-writable export cannot arm it.
function Get-Post155Activation($C,[datetimeoffset]$Issued) {
    return "windows-10-l2-activation-v1`nledger=13`nowner=kuro1337WStuff`ncomment=$($C.GrantId)`nissued=$($Issued.UtcDateTime.ToString('yyyy-MM-ddTHH:mm:ssZ'))`nexpires=$($C.Expires)`ncampaign=$($C.Campaign)`nvm=$($C.VmId)`nplan=$($C.PlanSha256)`nmanifest=$($C.ManifestSha256)`npolicy=$($C.PolicySha256)`nrows=$($C.Rows.Count)`nbody=$($C.OwnerText)`n"
}

function Open-Post155Activation($C,[switch]$Activate) {
    $leaf='campaign.activation'; $path=Join-Path $C.Root $leaf
    if ($Activate) {
        # Do not mint another lease in a spent, failed, or already active store.
        $permitted=@($wcScripts)+@('Post155Terminal.ps1','campaign.plan','code.manifest','grant.id','media')
        foreach ($entry in [IO.Directory]::EnumerateFileSystemEntries($C.Root)) {
            if ([IO.Path]::GetFileName($entry) -cnotin $permitted) { throw 'Activation requires a pristine, never activated campaign store.' }
        }
        $comment=Read-WindowsCampaignOwnerComment $C.GrantId
        $C.Issued=Assert-WindowsCampaignGrant $C $comment ([datetimeoffset]::UtcNow)
        Assert-WindowsCampaignLive $C
        Write-WindowsCampaignRecord $C $leaf (Get-Post155Activation $C $C.Issued)
    }
    if (![IO.Directory]::GetFileSystemEntries($C.Root,$leaf).Length) { throw 'No protected campaign activation. Only -Execute -Activate may verify the selected grant online.' }
    $record=Read-WindowsCampaignRecord $C $leaf
    $m=[regex]::Match($record.Text,"(?m)^issued=($wcUtc)$")
    if (!$m.Success) { throw 'Invalid protected activation timestamp.' }
    $C.Issued=ConvertTo-WindowsCampaignTime $m.Groups[1].Value
    if ($record.Text -cne (Get-Post155Activation $C $C.Issued) -or $C.Expiry -le $C.Issued -or $C.Expiry -gt $C.Issued.AddHours(15)) { throw 'Protected activation does not bind this grant, plan, identity, row budget and cutoff.' }
    $C.Pins.Add($path,$record.Hash)
}

function Assert-Post155Source($C,$Handles) {
    if ($null -eq $Handles) { throw 'Original 155 and listed media must be held for this invocation.' }
    $r153=Get-Post153Roots; $r154=Get-Post154Roots
    $C.AncestorVetoDirs=@($r153.Source,(Join-Path $r153.Source 'media'),$r153.Custody,$r154.Source,(Join-Path $r154.Source 'media'),$r154.Custody,$C.Source,(Join-Path $C.Source 'media'))
    foreach ($dir in $C.AncestorVetoDirs) { Assert-WindowsCampaignNoStop $dir }
    # Local history is evidence, never current authority. Verify exact original
    # bytes; running 155 never contained a second row or a permission to stop it.
    foreach ($pair in @(@('campaign.plan',$wc155Plan),@("$wc155Run.boot.json",$wc155Boot),@("$wc155Run.complete",$wc155Complete),
            @("$wc155Run.console-15.png",'4f46d77ed81b26d142bb5c7b792670c889ffb13928f88d31bbe328e971241774'),@("media\$wcDevice.iso",$wcDevice))) {
        $s=Open-Post153Input $Handles $C.Source $pair[0]
        if ((Get-FileHash -InputStream $s -Algorithm SHA256).Hash.ToLowerInvariant() -cne $pair[1]) { throw 'Original protected 155 evidence or DVD changed.' }
    }
    foreach ($r in $C.Rows) {
        $s=Open-Post153Input $Handles $C.Root ("media\"+$r.iso)
        if ((Get-FileHash -InputStream $s -Algorithm SHA256).Hash.ToLowerInvariant() -cne $r.sha256) { throw 'Listed campaign media changed.' }
    }
}

function Add-WindowsCampaignManifestPins($C) {
    $mp=Join-Path $C.Root 'code.manifest'; $manifest=Get-WindowsCampaignFile $mp $C.Root -Text
    if ($manifest.Hash -cne $C.ManifestSha256) { throw 'Not the selected manifest bytes.' }; $C.Pins.Add($mp,$manifest.Hash)
    $lines=$manifest.Text.Split("`n")
    $names=@($wcScripts); if ($C['Post155']) { $names+='Post155Terminal.ps1' }
    if ($lines.Count -ne $names.Count+1 -or $lines[-1] -cne '') { throw 'Expected canonical campaign script manifest.' }
    for ($i=0;$i -lt $names.Count;$i++) {
        $name=$names[$i]; $expr="\A($wcHash)  "+[regex]::Escape($name)+'\z'
        if ($lines[$i] -cnotmatch $expr) { throw 'Unexpected code manifest entry.' }; $C.Pins.Add((Join-Path $C.Root $name),$Matches[1])
    }
}

# Hold checked, single-link handles without write/delete sharing. Subsequent
# verification reads exactly these objects; the foreground caller owns disposal.
function Open-Post153Input($Handles,[string]$Root,[string]$Leaf) {
    $path=Join-Path $Root $Leaf
    Assert-WindowsCampaignProtection $path $Root
    $s=Open-WindowsCampaignFile $path; $Handles.Add($s)
    return $s
}

function Open-WindowsCampaignHistoryFiles($Handles,[string]$Source,[string]$Run) {
    foreach ($name in @('campaign.plan','grant.id','campaign.bound','code.manifest') + $wcScripts) {
        $null=Open-Post153Input $Handles $source $name
    }
    foreach ($suffix in 'intent','complete','boot.json','checkpoint.json','mount.json','firmware.json','started.json','console-1.png','console-5.png','console-15.png') {
        $null=Open-Post153Input $Handles $source "$run.$suffix"
    }
}

function Assert-WindowsCampaignHistoricalBinding($Old) {
    $Old.Pins=@{}
    Add-WindowsCampaignManifestPins $Old
    foreach ($name in $wcScripts) {
        $p=Join-Path $Old.Root $name
        if ((Get-WindowsCampaignFile $p $Old.Root).Hash -cne $Old.Pins[$p]) { throw 'Original campaign code changed.' }
    }
    if ((Read-WindowsCampaignRecord $Old 'grant.id').Text -cne [string]$Old.GrantId -or
        (Read-WindowsCampaignRecord $Old 'campaign.bound').Text -cne (Get-WindowsCampaignBinding $Old)) { throw 'Historical grant selector or binding changed.' }
}

function Assert-Post153History($C,$Handles) {
    $source=$C.Source; $custody=$C.Custody; $run=$wcSourceRun
    foreach ($dir in $source,(Join-Path $source 'media'),$custody) { Assert-WindowsCampaignNoStop $dir }
    Open-WindowsCampaignHistoryFiles $Handles $source $run
    $old=Get-WindowsCampaignPlan (Join-Path $source 'campaign.plan')
    if ($old.PlanSha256 -cne $wcSourcePlan -or $old.Rows.Count -ne 1 -or $old.Rows[0].run -cne $run -or
        $old.Rows[0].trial -ne 153 -or $old.Rows[0].sha256 -cne $wcDvdPins.return) { throw 'Not the original one-row 153 plan.' }
    $old.Root=$source; $old.GrantId=$wcSourceGrant
    Assert-WindowsCampaignHistoricalBinding $old
    # Evaluate the spent historical decision AT issuance, never as current authority.
    $at=ConvertTo-WindowsCampaignTime $wcSourceIssued
    $old.Issued=Assert-WindowsCampaignGrant $old (Read-WindowsCampaignOwnerComment $wcSourceGrant) $at
    if ($old.Issued -ne $at) { throw 'Historical owner identity changed.' }
    $row=$old.Rows[0]; $intent=Read-WindowsCampaignRecord $old "$run.intent"; $done=Read-WindowsCampaignRecord $old "$run.complete"
    $boot=Read-WindowsCampaignBoot $old $row $wcSourceBoot
    $base=$C.Baseline
    if ($intent.Text -cne (Get-WindowsCampaignIntent $old $row 'none') -or $done.Hash -cne $wcSourceComplete -or
        $done.Text -cne "windows-10-l2-complete-v1 $($intent.Hash) Observed $wcSourceBoot $($boot.Effects)`n" -or
        $boot.Parent -cne $old.Baseline.parent -or $boot.Child -cne $wcSourceChild -or
        ($base.ids -join ',') -cne (@(@($old.Baseline.ids)+$boot.Child+$base.parent | Sort-Object) -join ',')) { throw 'Broken original 153 completion or lineage.' }
    # No copy or fallback: only the two fixed hash-named files qualify.
    foreach ($image in @(@($source,$row),@($C.Root,$C.Rows[0]))) {
        $s=Open-Post153Input $Handles $image[0] ("media\"+$image[1].iso)
        if ((Get-FileHash -InputStream $s -Algorithm SHA256).Hash.ToLowerInvariant() -cne $image[1].sha256) { throw 'Protected media digest mismatch.' }
    }
    Assert-Post153Custody $C $Handles
    $C.OriginalBaseline=$old.Baseline
}

function Assert-Post154History($C,$Handles) {
    $roots154=Get-Post154Roots; $roots153=Get-Post153Roots
    $source=$C.Source; $run=$wc154Run
    if ($C.Root -cne $roots154.Next -or $source -cne $roots154.Source -or $source -cne $roots153.Next -or $C.Custody -cne $roots154.Custody) { throw 'Not the fixed post-154 lineage.' }
    foreach ($dir in $source,(Join-Path $source 'media'),$C.Custody) { Assert-WindowsCampaignNoStop $dir }
    # InspectOnly, partial application, unexpected custody files, and a missing
    # Off receipt are not a baseline. Reject before fetching any ledger history.
    $names=@([IO.Directory]::GetFileSystemEntries($C.Custody) | ForEach-Object { [IO.Path]::GetFileName($_) })
    $want='Invoke-W04TerminalCustody.ps1','intent.json','saved.json','poweroff.json','off.json'
    if ($names.Count -ne $want.Count -or @(Compare-Object $want $names -CaseSensitive).Count) { throw 'Incomplete or unexpected 154 custody store.' }

    Open-WindowsCampaignHistoryFiles $Handles $source $run
    $old=Get-WindowsCampaignPlan (Join-Path $source 'campaign.plan')
    if (!$old.Post153 -or $old.Campaign -cne $wc154Campaign -or $old.PlanSha256 -cne $wc154Plan -or $old.ManifestSha256 -cne $wc154Manifest -or
        $old.Rows.Count -ne 1 -or $old.MaxAttempts -ne 1 -or $old.Rows[0].trial -ne 154 -or $old.Rows[0].run -cne $run -or
        $old.Rows[0].sha256 -cne $wcCaller -or $old.Rows[0].issue -ne 219 -or $old.Rows[0].gate -cne 'W04') { throw 'Not the original #301 one-row 154 campaign.' }
    $old.Root=$source; $old.Source=$roots153.Source; $old.Custody=$roots153.Custody; $old.GrantId=$wc154Grant
    Assert-WindowsCampaignHistoricalBinding $old
    # Authenticates and locks the 153 release/spend/custody and both the
    # protected return and caller ISOs. Two historical GETs, once per open.
    Assert-Post153History $old $Handles
    $at=ConvertTo-WindowsCampaignTime $wc154Issued
    $old.Issued=Assert-WindowsCampaignGrant $old (Read-WindowsCampaignOwnerComment $wc154Grant) $at
    if ($old.Issued -ne $at -or $old.Issued -lt $old.VerifiedOff) { throw 'Original 154 decision did not follow 153 Off.' }
    $row=$old.Rows[0]; $intent=Read-WindowsCampaignRecord $old "$run.intent"; $complete=Read-WindowsCampaignRecord $old "$run.complete"
    $boot=Read-WindowsCampaignBoot $old $row $wc154Boot
    if ($intent.Hash -cne $wc154Intent -or $intent.Text -cne (Get-WindowsCampaignIntent $old $row 'none') -or $complete.Hash -cne $wc154Complete -or
        $complete.Text -cne "windows-10-l2-complete-v1 $($intent.Hash) Observed $wc154Boot $($boot.Effects)`n" -or
        $boot.Parent -cne $old.Baseline.parent -or $boot.Child -cne $wc154Child -or $boot.Child -cin $old.Baseline.ids -or
        ($C.Baseline.ids -join ',') -cne (@(@($old.Baseline.ids)+$boot.Child+$C.Baseline.parent | Sort-Object) -join ',')) { throw 'Broken original 154 spend, effects or checkpoint lineage.' }
    $C.Baseline.prior=$old.Baseline; $C.Baseline.original=$old.OriginalBaseline
    $loader=Open-WindowsCampaignFile $old.OriginalBaseline.dvdPath; $Handles.Add($loader)
    if ((Get-FileHash -InputStream $loader -Algorithm SHA256).Hash.ToLowerInvariant() -cne $old.OriginalBaseline.dvdSha256) { throw 'Historical loader media digest mismatch.' }
    $target=Open-Post153Input $Handles $C.Root ("media\"+$C.Rows[0].iso)
    if ((Get-FileHash -InputStream $target -Algorithm SHA256).Hash.ToLowerInvariant() -cne $wcDevice) { throw 'Protected source-device media digest mismatch.' }
    $C.AncestorVetoDirs=@($old.Source,(Join-Path $old.Source 'media'),$old.Custody)
    Assert-Post154Custody $C $Handles $boot.Finished
}

function Assert-Post154Custody($C,$Handles,[datetimeoffset]$Finished) {
    $module=Open-Post153Input $Handles $C.Custody 'Invoke-W04TerminalCustody.ps1'
    if ((Get-FileHash -InputStream $module -Algorithm SHA256).Hash.ToLowerInvariant() -cne $wc154Module) { throw 'Not the installed and inspected #310 module.' }
    $files=@{}
    foreach ($phase in 'intent','saved','poweroff','off') {
        $leaf="$phase.json"; $null=Open-Post153Input $Handles $C.Custody $leaf
        $files[$phase]=Get-WindowsCampaignFile (Join-Path $C.Custody $leaf) $C.Custody -Text
        if ($files[$phase].Length -gt 16384) { throw 'Oversized 154 custody proof.' }
    }
    $off=ConvertFrom-Json $files.off.Text -ErrorAction Stop
    if ($files.off.Hash -cne $C.Off -or $off.approval_id -isnot [string] -or $off.approval_id -cnotmatch '\A[1-9][0-9]{0,18}\z' -or
        [long]$off.approval_id -le $wc154Grant -or $C.GrantId -le [long]$off.approval_id) { throw '154 Off bytes or separate grant identity mismatch.' }
    $inspection=(ConvertFrom-Json $files.intent.Text -ErrorAction Stop).inspection_json
    if ($inspection -isnot [string] -or !$inspection.Length) { throw 'Missing 154 inspection.' }
    $sha=[Security.Cryptography.SHA256]::Create()
    try { $digest=[BitConverter]::ToString($sha.ComputeHash([Text.Encoding]::UTF8.GetBytes($inspection))).Replace('-','').ToLowerInvariant() }
    finally { $sha.Dispose() }
    if ($digest -cne $wc154Inspection) { throw 'Wrong original locked 154 inspection.' }
    $inventory=(ConvertFrom-Json $inspection -ErrorAction Stop).original_inventory
    if ($inventory -isnot [array] -or $inventory.Count -ne 24 -or (Get-WindowsCampaignLineHash @($inventory.id)) -cne $wc154Ids -or
        (Get-WindowsCampaignLineHash @($inventory | ForEach-Object { "$($_.id)|$($_.parent)|$($_.state)" })) -cne $wc154Tree) { throw 'Wrong locked 154 inventory or predecessor edges.' }
    foreach ($node in $inventory) {
        if ($node.name -cmatch "\A(?:HvQueue|Windows campaign) before ($wcRun)\z" -and $Matches[1] -cin $C.Campaign,$C.Rows[0].run) { throw 'Run or campaign identity already present in 154 checkpoint history.' }
    }
    if ($off.apply_pid -isnot [int] -or $off.verify_pid -isnot [int] -or $off.apply_pid -le 0 -or $off.verify_pid -le 0 -or $off.verify_pid -eq $off.apply_pid -or
        $off.observed_utc_ticks -isnot [string] -or $off.observed_utc_ticks -cnotmatch '\A[1-9][0-9]{17}\z') { throw '154 poweroff and verification must have distinct processes and ordered observations.' }
    # Read UTC text without JSON date coercion. The original writer used the
    # native UTC clock's round-trip format for Off, and tick strings for poweroff.
    $stamp=[regex]::Match($files.off.Text,'"verified_utc":"([0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}\.[0-9]{7}Z)"').Groups[1].Value
    $verified=[datetimeoffset]::ParseExact($stamp,"yyyy-MM-dd'T'HH:mm:ss.fffffff'Z'",[Globalization.CultureInfo]::InvariantCulture,[Globalization.DateTimeStyles]::AssumeUniversal)
    $cutoff=ConvertTo-WindowsCampaignTime $off.expires
    $ticks=[long]$off.observed_utc_ticks
    if ($ticks -le $Finished.UtcDateTime.Ticks -or $ticks -ge $verified.UtcDateTime.Ticks -or $verified -ge $cutoff -or $verified -gt [datetimeoffset]::UtcNow) { throw 'Impossible 154 boot/poweroff/verification order or cutoff.' }

    # Rebuild the four closed records in the exact order written by #310.
    # Its intent predicts a Saved plane; each subsequent receipt must report an
    # actual, matching observation. A prediction is never promoted to evidence.
    foreach ($phase in 'intent','saved','poweroff','off') {
        $r=[ordered]@{stage='154-preserve-v1';phase=$phase;vm=$wcVm;run=$wc154Run;source_plan_sha256=$wc154Plan;source_boot_sha256=$wc154Boot;source_complete_sha256=$wc154Complete;
            module_sha256=$wc154Module;inspection_sha256=$wc154Inspection;approval_id=$off.approval_id;expires=$off.expires;operation='checkpoint-standard-once-verify-saved-turnoff-once';
            saved_parent=$wc154Child;live_rgb565_sha256=$wc154Live;expected_saved_rgb565_sha256=$wc154Saved}
        if ($phase -ceq 'intent') { $r.inspection_json=$inspection } else {
            $r.saved_checkpoint=$C.Baseline.parent; $r.checkpoint_ids=$C.Baseline.ids; $r.intent_sha256=$files.intent.Hash; $r.observed_saved_rgb565_sha256=$wc154Saved
        }
        if ($phase -cin 'poweroff','off') {
            $r.saved_receipt_sha256=$files.saved.Hash; $r.state='Off'; $r.observed_utc_ticks=$off.observed_utc_ticks; $r.apply_pid=$off.apply_pid
        }
        if ($phase -ceq 'off') { $r.poweroff_receipt_sha256=$files.poweroff.Hash; $r.verified_utc=$stamp; $r.verify_pid=$off.verify_pid }
        if (![string]::Equals($files[$phase].Text,(ConvertTo-Json -InputObject $r -Depth 6 -Compress),[StringComparison]::Ordinal)) { throw "Broken #310 custody receipt: $phase" }
    }
    $body="AUTHORIZE 154 TERMINAL CUSTODY v1: ledger=13 bench=A vm=$wcVm plan=$wc154Plan run=$wc154Run module=$wc154Module inspection=$wc154Inspection operation=checkpoint-standard-once-verify-saved-turnoff-once expires=$($off.expires); one Standard checkpoint, verify Saved frame then one TurnOff; fresh verify Off only. B held; STOP veto; no retry or boot."
    $issued=Get-WindowsLedgerIssueTime ([long]$off.approval_id) $body (Read-WindowsCampaignOwnerComment ([long]$off.approval_id))
    if ($issued -le $Finished -or $issued.UtcDateTime.Ticks -gt $ticks -or $cutoff -gt $issued.AddHours(24)) { throw 'Power-off outside the distinct 154 custody decision window.' }
    $C.VerifiedOff=$verified
}

function Assert-Post153StringFields($Record,$Expected) {
    foreach ($key in $Expected.Keys) {
        $p=$Record.PSObject.Properties[$key]
        if (!$p -or $p.Name -cne $key -or $p.Value -isnot [string] -or $p.Value -cne $Expected[$key]) { throw "Custody field mismatch: $key" }
    }
}

function Assert-Post153Custody($C,$Handles) {
    $records=@{}; $hash=@{}
    foreach ($phase in 'intent','saved','poweroff','off') {
        $leaf="$phase.json"; $null=Open-Post153Input $Handles $C.Custody $leaf
        $f=Get-WindowsCampaignFile (Join-Path $C.Custody $leaf) $C.Custody -Text
        if ($f.Length -gt 16384) { throw 'Oversized custody proof.' }
        $hash[$phase]=$f.Hash; $records[$phase]=ConvertFrom-Json $f.Text -ErrorAction Stop
    }
    $off=$records.off
    if ($hash.off -cne $C.Off -or $off.approval_id -isnot [string] -or $off.approval_id -cnotmatch '\A[1-9][0-9]{0,18}\z' -or
        [long]$off.approval_id -le $wcSourceGrant -or $C.GrantId -le [long]$off.approval_id) { throw 'Custody Off bytes or separate grant identity mismatch.' }
    $module=Open-Post153Input $Handles $C.Custody 'Invoke-Preserve153.ps1'
    $moduleHash=(Get-FileHash -InputStream $module -Algorithm SHA256).Hash.ToLowerInvariant()
    $i=$records.intent.inspection_json
    if ($i -isnot [string] -or !$i.Length) { throw 'Missing original custody inspection.' }
    $sha=[Security.Cryptography.SHA256]::Create()
    try { $inspectionHash=[BitConverter]::ToString($sha.ComputeHash([Text.Encoding]::UTF8.GetBytes($i))).Replace('-','').ToLowerInvariant() }
    finally { $sha.Dispose() }
    if ($moduleHash -cne $wcCustodyModule -or $inspectionHash -cne $wcCustodyInspection) { throw 'Not the reviewed trial 153 custody module and locked inspection.' }
    if ($off.apply_pid -isnot [int] -or $off.verify_pid -isnot [int] -or $off.apply_pid -le 0 -or $off.verify_pid -le 0 -or
        $off.apply_pid -eq $off.verify_pid) { throw 'Off verification must be independent of apply.' }
    $C.VerifiedOff=if ($off.verified_utc -is [datetime]) { [datetimeoffset]$off.verified_utc } else {
        [datetimeoffset]::ParseExact($off.verified_utc,"yyyy-MM-dd'T'HH:mm:ss.fffffff'Z'",[Globalization.CultureInfo]::InvariantCulture,[Globalization.DateTimeStyles]::AssumeUniversal)
    }
    $power=$records.poweroff
    if ($power.apply_pid -isnot [int] -or $power.apply_pid -ne $off.apply_pid -or $power.observed_utc_ticks -isnot [string] -or
        $power.observed_utc_ticks -cnotmatch '\A[1-9][0-9]{17}\z' -or [long]$power.observed_utc_ticks -ge $C.VerifiedOff.UtcDateTime.Ticks -or
        $C.VerifiedOff -ge (ConvertTo-WindowsCampaignTime $off.expires)) { throw 'Inconsistent custody observation time or process.' }
    # Verify historical consent at the actual power-off, not at the successor
    # boot. A receipt naming a real owner comment is not itself consent.
    $text="AUTHORIZE 153 TERMINAL CUSTODY v1: ledger=13 bench=A vm=$wcVm plan=$wcSourcePlan run=$wcSourceRun module=$moduleHash inspection=$inspectionHash operation=checkpoint-standard-once-verify-saved-turnoff-once expires=$($off.expires); one Standard checkpoint, verify Saved frame then one TurnOff; fresh verify Off only. B held; STOP veto; no retry or boot."
    $issued=Get-WindowsLedgerIssueTime ([long]$off.approval_id) $text (Read-WindowsCampaignOwnerComment ([long]$off.approval_id))
    if ($issued.UtcDateTime.Ticks -gt [long]$power.observed_utc_ticks -or (ConvertTo-WindowsCampaignTime $off.expires) -gt $issued.AddHours(24)) { throw 'Power-off outside custody decision window.' }
    $common=@{stage='153-preserve-v1';vm=$wcVm;run=$wcSourceRun;source_plan_sha256=$wcSourcePlan;source_boot_sha256=$wcSourceBoot
        source_complete_sha256=$wcSourceComplete;saved_parent=$wcSourceChild;approval_id=$off.approval_id;expires=$off.expires
        inspection_sha256=$inspectionHash;module_sha256=$moduleHash
        operation='checkpoint-standard-once-verify-saved-turnoff-once';saved_rgb565_sha256=$wcSavedRgb
        live_rgb565_sha256='40c1f0cc15a13fccf3df875c0f540fcf422074c8871c8295381b1d3158df7233'}
    foreach ($phase in 'intent','saved','poweroff','off') {
        $r=$records[$phase]; $common.phase=$phase
        if ($phase -ceq 'saved') { $common.intent_sha256=$hash.intent; $common.saved_checkpoint=$C.Baseline.parent }
        if ($phase -ceq 'poweroff') { $common.saved_receipt_sha256=$hash.saved; $common.state='Off'; $common.observed_utc_ticks=$power.observed_utc_ticks }
        if ($phase -ceq 'off') { $common.poweroff_receipt_sha256=$hash.poweroff }
        Assert-Post153StringFields $r $common
        if ($phase -cne 'intent') {
            if ($r.checkpoint_ids -isnot [array] -or $r.checkpoint_ids.Count -ne 23) { throw 'Wrong custody inventory length.' }
            for ($i=0;$i -lt 23;$i++) {
                if ($r.checkpoint_ids[$i] -isnot [string] -or $r.checkpoint_ids[$i] -cne $C.Baseline.ids[$i]) { throw 'Wrong custody checkpoint identity.' }
            }
        }
    }
}

function Write-WindowsCampaignRecord($C,[string]$Leaf,[string]$Text) {
    if ($Leaf -cne 'campaign.bound' -and !($C['Post155'] -and $Leaf -ceq 'campaign.activation') -and $Leaf -cnotmatch "\A$wcRun\.(?:intent|complete)\z") { throw 'Unrecognized durable campaign record.' }
    # All names come from validated row identity/closed suffixes. CreateNew is
    # the spend operation. Never replace, erase, or repair a partial receipt.
    $path=Join-Path $C.Root $Leaf; Assert-WindowsCampaignProtection $C.Root $C.Root
    $bytes=[Text.UTF8Encoding]::new($false,$true).GetBytes($Text)
    $f=[IO.FileStream]::new($path,[IO.FileMode]::CreateNew,[IO.FileAccess]::Write,[IO.FileShare]::None,4096,[IO.FileOptions]::WriteThrough)
    try { $f.Write($bytes,0,$bytes.Length); $f.Flush($true) } finally { $f.Dispose() }
    Assert-WindowsCampaignProtection $path $C.Root
}

function Read-WindowsCampaignRecord($C,[string]$Leaf) {
    return Get-WindowsCampaignFile -Path (Join-Path $C.Root $Leaf) -ProtectedRoot $C.Root -Text
}

function Get-WindowsCampaignBinding($C) { return "windows-10-l2-bound-v1 $($C.PlanSha256) $($C.ManifestSha256) $($C.GrantId) $($C.VmId)`n" }
function Get-WindowsCampaignIntent($C,$Row,[string]$Prior) { return "windows-10-l2-intent-v1 $($C.PlanSha256) $($C.GrantId) $($Row.trial) $($Row.run) $($Row.issue) $($Row.gate) $($Row.sha256) prior=$Prior`n" }

function Read-WindowsCampaignBoot($C,$Row,[string]$Pin) {
    $boot=Read-WindowsCampaignRecord $C ($Row.run+'.boot.json')
    if ($Pin -cnotmatch "\A$wcHash\z" -or $boot.Hash -cne $Pin) { throw 'Missing or changed attributed boot receipt.' }
    $b=ConvertFrom-Json -InputObject $boot.Text -ErrorAction Stop
    if ($b.run -cne $Row.run -or ($b.trial -isnot [int] -and $b.trial -isnot [long]) -or $b.trial -ne $Row.trial -or $b.vm -cne $C.VmId -or $b.media -cne $Row.sha256 -or $b.phase -cne 'boot' -or $b.data.state -cne 'Running' -or
        $b.data.iso -cne $Row.iso -or $b.data.parent -cnotmatch "\A$wcGuid\z" -or $b.data.child -cnotmatch "\A$wcGuid\z" -or $b.data.parent -ceq $b.data.child) { throw 'Boot receipt is not a same-row witnessed boot.' }
    $hashes=foreach ($phase in 'checkpoint','mount','firmware','started') {
        $effect=Read-WindowsCampaignRecord $C ($Row.run+".$phase.json")
        $e=ConvertFrom-Json -InputObject $effect.Text -ErrorAction Stop
        if ($e.phase -cne $phase -or $e.run -cne $b.run -or $e.vm -cne $b.vm -or $e.media -cne $b.media -or ($e.trial -isnot [int] -and $e.trial -isnot [long]) -or $e.trial -ne $Row.trial -or
            $e.data.parent -cne $b.data.parent -or $e.data.child -cne $b.data.child -or ($phase -ceq 'started' -and ($e.data.state -cne 'Running' -or $e.data.startUtc -cne $b.data.startUtc))) { throw 'Inconsistent same-run effect/lineage receipt.' }
        $effect.Hash
    }
    if ($b.data.console -isnot [array] -or $b.data.console.Count -ne 3) { throw 'Incomplete boot observation window.' }
    $seconds=1,5,15
    for ($i=0;$i -lt 3;$i++) {
        $name=$Row.run+'.console-'+$seconds[$i]+'.png'; $frame=$b.data.console[$i]
        if ($frame.file -cne $name -or $frame.sha256 -cnotmatch "\A$wcHash\z") { throw 'Invalid attributed capture.' }
        $image=Get-WindowsCampaignFile (Join-Path $C.Root $name) $C.Root
        if (!$image.Length -or $image.Hash -cne $frame.sha256) { throw 'Missing or changed attributed capture.' }
    }
    $finished=if ($b.utc -is [datetime]) { [datetimeoffset]$b.utc } else {
        [datetimeoffset]::ParseExact($b.utc,"yyyy-MM-dd'T'HH:mm:ss.fffffff'Z'",[Globalization.CultureInfo]::InvariantCulture,[Globalization.DateTimeStyles]::AssumeUniversal)
    }
    if ($finished -lt $C.Issued -or $finished -gt [datetimeoffset]::UtcNow -or $finished -ge $C.Expiry) { throw 'Boot observation is outside its grant.' }
    return @{Effects=($hashes -join ' ');Parent=$b.data.parent;Child=$b.data.child;Finished=$finished}
}

function Read-WindowsCampaignReview($C,$Row,$Complete,[string]$Boot,[datetimeoffset]$BootUtc) {
    # A trusted reviewer extracts the run-tagged UTF-8 guest transcript from the
    # same cold boot, and publishes review LAST. Console PNGs are never read as
    # proof. The reviewer, not a screenshot classifier, attests guest provenance.
    $review=Read-WindowsCampaignRecord $C ($Row.run+'.review')
    $head="windows-10-l2-review-v1`nplan=$($C.PlanSha256)`ntrial=$($Row.trial)`nrun=$($Row.run)`nvm=$($C.VmId)`nmedia=$($Row.sha256)`ncompletion=$($Complete.Hash)`nboot=$Boot`n"
    $m=[regex]::Match($review.Text,'\A'+[regex]::Escape($head)+"guest=($wcHash)\nreviewer=([A-Za-z0-9][A-Za-z0-9._-]{0,63})\nutc=($wcUtc)\nresult=(kernel|installed|failed|ambiguous)\norderlyOff=(yes|no)\n\z")
    if (!$m.Success) { throw 'Invalid or cross-run external review.' }
    $stamp=ConvertTo-WindowsCampaignTime $m.Groups[3].Value
    if ($stamp -lt $C.Issued -or $stamp.ToUnixTimeSeconds() -lt $BootUtc.ToUnixTimeSeconds() -or $stamp -gt [datetimeoffset]::UtcNow -or $stamp -ge $C.Expiry) { throw 'External review is outside this boot or its authorization.' }
    $outcome=$m.Groups[4].Value
    if ($outcome -cin 'failed','ambiguous') {
        $C.Pins[(Join-Path $C.Root ($Row.run+'.review'))]=$review.Hash
        throw 'Reviewer stopped campaign: failed or ambiguous attempt.'
    }
    $guest=Read-WindowsCampaignRecord $C ($Row.run+'.guest')
    if ($guest.Hash -cne $m.Groups[1].Value) { throw 'Reviewed guest transcript changed.' }
    $guestHead="windows-10-l2-guest-v1`nrun=$($Row.run)`n"
    # Known Windows 10 client kernel builds. A bare build number, a WinPE
    # report, or an EFI/console badge cannot identify an installed L2 process.
    $build='10\.0\.(?:10240|10586|14393|15063|16299|17134|17763|18362|18363|1904[1-5])(?:\.(?:0|[1-9][0-9]{0,5}))?'
    if ($outcome -ceq 'kernel') {
        $proof="source=L2-kernel\nevent=kernel-start-after-loader\nbuild=$build\n"
        if ($Row.gate -cne 'W04' -or $m.Groups[5].Value -cne 'yes') { throw 'Continuation requires reviewed W04 kernel and orderly Off.' }
    } else {
        $proof="source=L2-user-process\nboot=cold-installed-not-WinPE-or-Setup\nprocess=[A-Za-z0-9_-]{1,64}\.exe\nbuild=$build\nvolume=Volume\{($wcGuid)\}\n"
        if ($Row.gate -cne 'W05') { throw 'Installed user-mode completion is confined to W05.' }
    }
    $verified=[regex]::Match($guest.Text,'\A'+[regex]::Escape($guestHead)+$proof+'\z')
    if (!$verified.Success -or ($outcome -ceq 'installed' -and $verified.Groups[1].Value -eq [guid]::Empty.ToString())) { throw 'Missing same-run qualifying guest transcript/build/volume.' }
    foreach ($entry in @(@('review',$review.Hash),@('guest',$guest.Hash))) {
        $key=Join-Path $C.Root ($Row.run+'.'+$entry[0]); if ($C.Pins.ContainsKey($key) -and $C.Pins[$key] -cne $entry[1]) { throw 'Accepted evidence changed.' }; $C.Pins[$key]=$entry[1]
    }
    return @{Outcome=$outcome;Hash=$review.Hash}
}

function Get-WindowsCampaignDecision($C) {
    Assert-WindowsCampaignLive $C
    $files=@{}; foreach ($path in [IO.Directory]::EnumerateFileSystemEntries($C.Root)) { $files.Add([IO.Path]::GetFileName($path),$true) }
    $bound=$files.ContainsKey('campaign.bound')
    $base=$C.Baseline
    if ($C['Post155']) {
        $stage=Get-Post155TerminalStage $C
        if ($stage -cne 'VerifiedOff') {
            if ($stage -cnotin 'Preserve','VerifyOff' -or $bound -or @($files.Keys -imatch "\A$wcRun\.").Count) { throw 'Row artifacts or invalid phase before verified terminal Off.' }
            return @{Action=$stage;Row=$C.Rows[0];Previous=$null}
        }
        $base=Get-Post155VerifiedBase $C
        $C.ColdBase=$base
    }
    if ($bound -and (Read-WindowsCampaignRecord $C 'campaign.bound').Text -cne (Get-WindowsCampaignBinding $C)) { throw 'This campaign store was already bound to a different release.' }
    $previous=$null; $prior='none'; $decision=$null
    $parent=$base.parent; $ids=@{}; foreach ($id in $base.ids) { $ids.Add($id,$true) }
    foreach ($row in $C.Rows) {
        $names=@($files.Keys | Where-Object { $_.StartsWith($row.run+'.',[StringComparison]::OrdinalIgnoreCase) })
        if ($decision -or !$names.Count) {
            if ($names.Count -or (!$decision -and !$previous -and $bound)) { throw 'Unexpected future spend or partial initial binding.' }
            if (!$decision) { $decision=@{Action='Ready';Row=$row;Previous=$previous;Prior=$prior} }; continue
        }
        if (!$bound -or !$files.ContainsKey($row.run+'.intent') -or !$files.ContainsKey($row.run+'.complete')) { throw 'Orphan artifact or partial attempt: spent, never retry.' }
        $intent=Read-WindowsCampaignRecord $C ($row.run+'.intent')
        if ($intent.Text -cne (Get-WindowsCampaignIntent $C $row $prior)) { throw 'Unknown or disconnected campaign spend.' }
        $complete=Read-WindowsCampaignRecord $C ($row.run+'.complete')
        $prefix="windows-10-l2-complete-v1 $($intent.Hash) "
        $m=[regex]::Match($complete.Text,'\A'+[regex]::Escape($prefix)+"Observed ($wcHash) ($wcHash $wcHash $wcHash $wcHash)\n\z")
        if (!$m.Success) { throw 'Failed, partial or ambiguous boot outcome.' }
        $boot=$m.Groups[1].Value
        $observation=Read-WindowsCampaignBoot $C $row $boot
        if ($observation.Effects -cne $m.Groups[2].Value) { throw 'Protected effect bytes changed after completion.' }
        if ($observation.Parent -cne $parent -or $observation.Child -eq [guid]::Empty.ToString() -or $ids.ContainsKey($observation.Child)) { throw 'Broken campaign checkpoint lineage.' }
        $parent=$observation.Child; $ids.Add($parent,$true)
        foreach ($pair in @(@('intent',$intent.Hash),@('complete',$complete.Hash),@('boot.json',$boot))) {
            $C.Pins[(Join-Path $C.Root ($row.run+'.'+$pair[0]))]=$pair[1]
        }
        if (!$files.ContainsKey($row.run+'.review')) { $decision=@{Action='Wait';Row=$row;Previous=$previous}; continue }
        $review=Read-WindowsCampaignReview $C $row $complete $boot $observation.Finished; $prior=$review.Hash; $previous=$row
        if ($review.Outcome -ceq 'installed') { $decision=@{Action='Done';Row=$row;Previous=$row} }
    }
    foreach ($leaf in $files.Keys) {
        if ($leaf -imatch ('\A('+ $wcRun +')\.(.*)\z') -and ($Matches[1] -cnotin $C.Rows.run -or
            $Matches[2] -cnotin 'intent','complete','checkpoint.json','mount.json','firmware.json','started.json','boot.json','console-1.png','console-5.png','console-15.png','guest','review')) { throw 'Foreign or unrecognized attempt artifact in campaign store.' }
    }
    if ($decision) { return $decision }; return @{Action='Exhausted';Row=$previous;Previous=$previous}
}

function Start-WindowsCampaignAttempt($C,$Row) {
    $decision=Get-WindowsCampaignDecision $C
    if ($decision.Action -cne 'Ready' -or ![object]::ReferenceEquals($decision.Row,$Row) -or $C.ActiveRun) { throw 'Row is not the next unspent campaign attempt.' }
    if (!$C['Post155']) {
        $issued=Assert-WindowsCampaignGrant $C (Read-WindowsCampaignOwnerComment $C.GrantId) ([datetimeoffset]::UtcNow)
        if ($issued -ne $C.Issued) { throw 'Campaign owner decision changed.' }
    }
    Assert-WindowsCampaignLive $C
    if (!$decision.Previous) { Write-WindowsCampaignRecord $C 'campaign.bound' (Get-WindowsCampaignBinding $C) }
    Write-WindowsCampaignRecord $C ($Row.run+'.intent') (Get-WindowsCampaignIntent $C $Row $decision.Prior)
    $C.ActiveRun=$Row.run
    $key=Join-Path $C.Root ($Row.run+'.intent'); $C.Pins[$key]=(Get-WindowsCampaignFile $key $C.Root).Hash
    Assert-WindowsCampaignLive $C
}

function Complete-WindowsCampaignAttempt($C,$Row,[ValidateSet('Observed','Failed')][string]$Result,[string]$BootSha256) {
    if (!$C.ActiveRun -or $C.ActiveRun -cne $Row.run -or ![object]::ReferenceEquals(@($C.Rows | Where-Object {$_.run -ceq $C.ActiveRun})[0],$Row)) { throw 'Only this invocation may complete its spent row.' }
    Assert-WindowsCampaignLive $C
    $intent=Read-WindowsCampaignRecord $C ($Row.run+'.intent')
    if ($Result -ceq 'Observed') { $detail=$BootSha256+' '+(Read-WindowsCampaignBoot $C $Row $BootSha256).Effects }
    elseif ($Result -ceq 'Failed' -and !$BootSha256) { $detail='none' } else { throw 'Invalid failed outcome.' }
    Write-WindowsCampaignRecord $C ($Row.run+'.complete') "windows-10-l2-complete-v1 $($intent.Hash) $Result $detail`n"
    $C.ActiveRun=$null
}
