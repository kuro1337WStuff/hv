# Hypervisor development journal

Development host: Ryzen 9 9950X. Firmware runs use the `HV-SVM-L1` Hyper-V VM; host-only checks are labeled separately. Neither qualifies the 9950X3D deployment target on bare metal.

**Start here:** [Current status, feature trials and integration order](status.md). The numbered sections further down describe the first integrated baseline, through 041. `main` now also carries the stock-board line recorded in [223](trials/223.md). Later feature evidence is published on `main` independently of its implementation; see [how trials are published](project-workflow.md).

**Benchmark and improvement records.** Every `hvbench` run pair gets its own record, and so does every change made to reduce exits. A change record states the previous record as its baseline, shows the exit counts before and after, and carries the three benchmark figures. The [benchmark ledger](benchmarks.md) has one row per record; artifacts are in `reports/hvbench/NNN/`.

**Naming the image.** From [237](trials/237.md) on, a record names each image it runs by the SHA-256 of its ISO and gives the toolchain version from the image's build record. A boot is tied to a commit by building at that commit and comparing hashes.

**[659 · The PC says `Ready` again, the full fifteen starts: eight lost ones cost 0.26 to 0.27 s each and no second key](trials/659.md) — `lab/link-start-ready` at `645fed7d`, image of `main` at `ffc9247d`.** Nothing declared. In eight of fifteen starts Windows on the PC lost the first `Ready`. All eight sessions opened under the first `Key`, 262 to 270 ms behind it, where trial 654 needed a second one and more than 1 s. Two starts without a loss took 22 and 76 ms, longer than expected; most of that time went by on the PC. Observed on VMware nested SVM and one Windows.

**[657 · Where the ticks of one trapped call go: nine tenths are the stores of nested table entries on the way into the page](trials/657.md) — `perf/trap-visit-cost` at `5c2e3875`.** Nothing declared, and `good=True` by its runner. Four boots of Windows, two of them with an instrument that times the parts of a page trap's exits. One trapped call took about 2.9 million ticks on this bench. The store of 2048 table entries at each visit was 91.9 % and 91.0 % of it, the debug registers 0.6 %. How much of a store is VMware's own work is not known. Observed on VMware nested SVM.

**[656 · The two page traps with the repaired program, and one boot with the tracking alone: the slow write needs no trap](trials/656.md) — `lab/chart-trap-rows` at `1910ec60`, images of `main` at `7dc2de9e`.** Nothing declared, and `good=False` by its runner, for a fault of its own: it missed the end of a tracking in a boot that had ended before one began. Ten boots, nine of which counted, with the four verdicts of trials 652 and 653 in both rounds. With the tracking on and no trap, a write to a code page that has just run was slow as well, in one boot. The program's second clock stood still in 14 of 20 bursts without the hypervisor too; why is not known. Observed on VMware nested SVM.

**[655 · The PC says `Ready` again: two lost ones cost 0.26 and 0.28 s and no second key; ended after 5 of 15 starts](trials/655.md) — `lab/link-start-ready` at `645fed7d`, image of `main` at `ffc9247d`.** Nothing declared, and not whole: VMware got no memory for the sixth start, and nine did not run. In two of the five starts that ran, Windows on the PC lost the first `Ready`. Both sessions opened under the first `Key`, where trial 654 needed a second one and 1 s. Observed on VMware nested SVM and one Windows.

**[654 · Who loses the PC's first packet at the start of the link: Windows on the PC, in 5 of 15 starts](trials/654.md) — `main` at `ffc9247d`.** Nothing declared. Fifteen starts without an operating system, with captures at the PC's adapter and on the bench's virtual network. In five the PC's first `Ready` never reached its adapter, the hypervisor dropped the four orders behind it, and the session opened 1 s later with the second `Key`. That the first order takes its place in a queue inside Windows is inferred. Observed on VMware nested SVM and one Windows.

**[653 · The two page traps again, two boots for each arm: the same rows, and reads that one clock finds longer](trials/653.md) — `lab/chart-trap-rows` at `c673fa7b`, images of `main` at `7dc2de9e`.** Nothing declared, and `good=True` by its runner. Eight boots, two for each arm of trial 652, with the same four verdicts in both rounds. The frame of an interrupt in front of the trapped instruction showed no RF; for one at the very resume that rests on little. With traps a counting clock found reads of the trapped page longer, by less than twice, and the cause is not known. That clock did not stand still more often above the image for analysts than without the hypervisor.

**[652 · What a program in Windows notices of two page traps: the time, and nothing else that was looked at](trials/652.md) — `lab/chart-trap-rows` at `f08a4c89`, images of `main` at `7dc2de9e`.** Nothing declared, and `good=True` by its runner. Four boots, one for each arm. The bytes of the code page, the program's own four breakpoints, and the flags that it sees were equal to Windows in VMware without the hypervisor. With the traps on, a call of a trapped place made 3.1 exits by the counts, and took about 0.7 ms on this bench; which part of that is long is not known. The program's second clock often stood still, without the hypervisor too.

**[651 · Windows with orders above the image whose own network port has a map of its own: one count not as expected](trials/651.md) — `feature/iommu-port-map` at `3c7b7e2c`.** Nothing declared. Windows on four processors with the hypervisor's own IOMMU on, and orders from the PC over the port that has a map with its rings only. All orders were answered, and no refused access was logged. The hypervisor dropped three packets early, as in 644; which ones is not known. Observed on VMware nested SVM with its virtual IOMMU.

**[650 · The declared series of the map for the hypervisor's network port: as declared](trials/650.md) — `feature/iommu-port-map` at `3c7b7e2c`.** Declared, and as declared. Seven boots without an operating system, four of them negatives with their own ends. The unit refused the port's read outside its rings with one, two and four processors, and the orders went on. Observed on VMware nested SVM with its virtual IOMMU.

**[649 · The map of the hypervisor's network port once more, behind the merge with main: all as expected](trials/649.md) — `feature/iommu-port-map` at `d8429332`.** Nothing declared. The eight boots of 648 without an operating system, four of them negatives, with new images. The port's read and write outside its rings each left a record, and the orders went on. With a map that leaves out the rings the unit had one record of the port where 648 had 16; the likely reason is fewer frames on the bench's cable. Observed on VMware nested SVM with its virtual IOMMU.

**[648 · The first boots with a map of its own for the hypervisor's network port: all as expected, and the port goes through the VM's IOMMU](trials/648.md) — `feature/iommu-port-map` at `10322f7a`.** Nothing declared. Eight boots without an operating system, four of them negatives. With a map that leaves out the rings the unit logged page faults of the port, and the PC was not found. With the right map the port's read and write outside its rings each left a record, and the orders went on. Observed on VMware nested SVM with its virtual IOMMU.

**[647 · Windows with orders over the serial line that is read less often: no byte lost](trials/647.md) — `perf/listen-fewer-looks` at `2630b86c`.** Nothing declared, and `good=True` by its runner. One course on four processors with the tracking, the call view and the page traps. The PC sent 11601 bytes and the hypervisor read 11601; no order was sent again. The serial port of this VM may hide a loss that a real port would have.

**[646 · The declared series of the port for orders that is read less often: as declared](trials/646.md) — `perf/listen-fewer-looks` at `2c783f48`.** Declared, and as declared. Twenty boots without an operating system, eleven of them negatives with their own stops. In a session without orders 28 or 29 of 100 exits looked at the port where the timer was not slow. One boot had a slow timer, as in 642 and 645, and why is not known.

**[645 · The first boots of the order fixtures behind the review: all as expected, and one timer that changed its rate](trials/645.md) — `perf/listen-fewer-looks` at `2630b86c`.** Nothing declared. Seventeen boots without an operating system, all as the posted text had expected, and each negative with its own stop. In one boot the fixture's timer was slow for a part of the time, and why is not known.

**[644 · Windows with orders above the image that reads its port less often: one count not as expected, and an order takes 13 ms](trials/644.md) — `perf/listen-fewer-looks` at `8ccfef43`.** Nothing declared, and `good=False` by its runner. One session on four processors. The hypervisor had dropped three packets early in the first session; 11 of 29 older starts without this change had such drops too. All orders were answered. Above an idle Windows one took about 13 ms, the time to the next interrupt of processor 0.

**[643 · The image for analysts that reads its port less often: about half of what it adds to one row is gone](trials/643.md) — `perf/listen-fewer-looks` at `8ccfef43`.** Nothing declared. Sixteen boots, fifteen that count, five for each of three arms. `ipi_wake_pingpong` took 72.07 µs, against 98.16 above the image for analysts of `main` and 49.85 above the plain one. Observed on VMware nested SVM, where the port is emulated. What one read of it costs there was not measured, and nothing is said about a real machine.

**[642 · The first boots of the images that read the port for orders less often](trials/642.md) — `perf/listen-fewer-looks` at `8ccfef43`.** Nothing declared. Twenty boots without an operating system, all as the posted text had expected, and each negative with its own stop. One boot had a slow timer, and why is not known.

**[641 · The declared series of the link that judges orders in its own memory: as declared](trials/641.md) — `fix/link-order-copy` at `303e271d`.** Declared, and as declared. Twelve boots without an operating system, five of them negatives with their own stops. Orders in packets worked as before. The repair itself needs a device that writes at the right moment, and only the host tests have one.

**[640 · The first boots of the images that judge orders in their own memory](trials/640.md) — `fix/link-order-copy` at `7a3ce38e`.** Nothing declared. The same twelve boots, all as the posted text had expected.

**[639 · Windows above the image that judges orders in its own memory](trials/639.md) — `fix/link-order-copy` at `7a3ce38e`.** Nothing declared. One session on four processors, with orders over the closed port and no packet dropped on either side. One mark of our own course was wrong: the start script of the Windows PE had run.

**[638 · The image for analysts with no order given, against the plain one: waking another processor takes twice as long](trials/638.md) — `main` at `d20ca1e9`.** Nothing declared. Fifteen boots, five for each of three arms, all with good clocks. By the rule fixed before, two of 32 rows are slower above the image for analysts than above the plain one: `ipi_wake_pingpong`, 98.27 against 49.63 µs, and `timer_wake_5ms`, by 1.9 %. The rest is unresolved. That the listening on the serial line is the cause is inferred.

**[637 · What the analysis costs, six arms with good clocks: exits counted, two for each call](trials/637.md) — `main` at `d20ca1e9`.** Nothing declared. The six arms of 636 again, one boot each, and the clocks good in all. Above the plain image Windows caused no exit during the benchmark; the image for analysts had 852 a second, nearly all from listening to the serial line. Each call of the watched program into a named library cost two exits. The PC was not quiet in the first two boots, so counts only.

**[636 · What the analysis costs, a first look: counts for four arms, and no usable control](trials/636.md) — `main` at `d20ca1e9`.** Nothing declared, and not good by its own rule. Six boots, one for each arm. The benchmark failed on the clocks of the machine in the arm without the hypervisor and in the one with the call view. Above the plain image Windows caused no exit during the benchmark; the image for analysts had 815 a second, nearly all from listening to the serial line.

**[635 · The call view in Windows with the repaired pause: paused in the loop and nowhere else](trials/635.md) — `feature/call-view` at `5504f605`.** Nothing declared. One session on four processors, the course of trial 626 again. No call of the program is missing, and 7 more were counted than it made, within the number that was posted before.

**[634 · The declared series of the call view with the repaired pause: as declared](trials/634.md) — `feature/call-view` at `5504f605`.** Declared, and as declared. All seventeen boots ended as posted, with the breakpoints in pages and five negative images among them. No short gap came in the loop, so the repair was not put to the test again.

**[633 · The declared series of the kernel questions again: as declared](trials/633.md) — `feature/ask-cpu` at `89080213`.** Declared. Three boots, all as declared. The two differences on every processor and the counts of trial 630 again. The line on which trial 632 failed had a bound this time and was 8 again on four processors.

**[632 · The declared series of the kernel questions: not as declared](trials/632.md) — `feature/ask-cpu` at `89080213`.** Declared. Three boots. Every answer came as declared. On four processors the hypervisor had counted 8 exits before the loader's first call, and the plan had pinned 1, a number that an interrupt can change.

**[631 · The loop of calls is paused in all twenty boots, with short gaps in eight of them](trials/631.md) — `feature/call-view` at `7f9dd855`.** Nothing declared. The boots of trial 629 again, with the repaired rule for the pause. Eight of the ten on two processors had the very short gaps that had hidden the loop before.

**[630 · The kernel questions again, with a count of what was not compared](trials/630.md) — `feature/ask-cpu` at `fa6f799c`.** Nothing declared. Three boots. The two differences of trial 627 again. On the first processor 990 answers were compared and equal, and 587 values were not compared.

**[629 · Why a loop of calls was not paused: a few very short gaps hid what an exit costs](trials/629.md) — `feature/call-view` at `e190f465`.** Nothing declared. Twenty boots with the old rule. On two processors five of ten were not paused, on four all ten were. The five had taken a gap of 7 to 9 ticks for the cost of an exit.

**[628 · The declared series of the call view: not as declared, one loop was not paused](trials/628.md) — `feature/call-view` at `3c151bd9`.** Declared, and not as declared. Ten of eleven boots ended as posted. Boot 2 stopped with `CALL NOT PAUSED`, and the cause was not known when the record was written.

**[627 · The same questions in kernel mode before and behind the entry: the first boots](trials/627.md) — `feature/ask-cpu` at `4614c156`.** Nothing declared. Three boots. Two answers differ on every processor, the two that were posted before. The posted count of equal answers said too much and is corrected in the record.

**[626 · The call view in Windows for the first time: no call of the program is missing](trials/626.md) — `feature/call-view` at `3c151bd9`.** Nothing declared. One session on four processors. A program of our own counted its calls too. 18 more were counted than it made, within the number that was posted before.

**[625 · The call view: the negatives, and the older orders beneath version 10](trials/625.md) — `feature/call-view` at `6d5c017b`.** Nothing declared. The seven boots that trial 624 could not run. Each ended as its text had expected.

**[624 · Which functions a program calls: the first boots of the call view](trials/624.md) — `feature/call-view` at `6d5c017b`.** Nothing declared. Four of eleven boots ran, with the numbers that were posted before. For the fifth the PC had no memory left.

**[623 · The call view: the VM did not start](trials/623.md) — `feature/call-view` at `6d5c017b`.** Nothing declared. No image ran, so there is no result.

**[622 · Windows above the repaired image with a closed port](trials/622.md) — `fix/link-track-tables` at `78b5f30b`.** Nothing declared. One session to its end, with the tables there. By its runner's rules it is not good: a rule did not know the present form of the lines about the processors. All four were above the hypervisor.

**[621 · Without the repair the same tracking runs out of tables](trials/621.md) — `main` at `2a6d2bee` with the test guest of `fix/link-track-tables`.** Nothing declared. The negative of trial 618, two boots. The tracking ended with `OFF=TABLES` in both.

**[620 · Why the VM's register 410h is not read: the read faults](trials/620.md) — `feature/leave-x2apic` at `ab8469fa`.** Nothing declared. Eight boots, all as the plan expects.

**[619 · With 24 processors the loader refuses to leave x2APIC mode](trials/619.md) — `feature/leave-x2apic` at `83b0b3cf`.** Nothing declared. Eight boots, all as the plan expects. One sentence of its reservation was wrong and is corrected.

**[618 · A tracking behind a closed port gets its tables](trials/618.md) — `fix/link-track-tables` at `78b5f30b`.** Nothing declared. Three boots with 1, 2 and 4 processors, with the numbers that the posted text expected.

**[613 · Windows above the hypervisor's own IOMMU on a machine that starts in x2APIC mode](trials/613.md) — `feature/leave-x2apic` at `c48767fb`.** Nothing declared. Three sessions, all to their end. It stands in the place of trial 605, which was posted and not run.

**[608 · Windows works, restarts and is reset above the hypervisor's own IOMMU after the loader has left x2APIC mode](trials/608.md) — `feature/leave-x2apic` at `ab8469fa`.** Declared. Three sessions, all as declared.

**[607 · The loader takes the processors out of x2APIC mode, or refuses by name](trials/607.md) — `feature/leave-x2apic` at `ab8469fa`.** Declared. Eight boots as declared, without an operating system.

**[604 · The loader takes the processors out of x2APIC mode: the first boots](trials/604.md) — `feature/leave-x2apic` at `c48767fb`.** Nothing declared. Six boots, all as the plan expects.

**[579 · Page traps on the merged revision: eight boots as declared](trials/579.md) — `feature/page-traps` at `b09feb15`.** Declared. The images of trial 602 with 1, 2 and 4 processors, three negatives, and the orders over the serial line. As declared.

**[614 · Page traps in Windows: the hits fit the calls, and the page of a loop is paused](trials/614.md) — `feature/page-traps` at `b09feb15`.** Nothing declared. Two sessions, both to their end with the same results. It stands in the place of trial 603, which was posted and not run.

**[602 · A page whose traps cost too much is paused, and one with rests is not](trials/602.md) — `feature/page-traps` at `aa3b1e71`.** Nothing declared. Eight boots. The new negative, which never pauses a page, stops in the part for it.

**[597 · Page traps in Windows for the first time: the hits fit the calls, and a loop does not end](trials/597.md) — `feature/page-traps` at `9ec9fc51`.** Nothing declared. Two sessions. The bound for a pause was a count that this machine did not reach.

**[595 · Page traps with the third repair and main merged: the counts of trial 592 again](trials/595.md) — `feature/page-traps` at `9ec9fc51`.** Nothing declared. Seven boots.

**[592 · Page traps with the repairs of the second review: the counts of trial 578 again](trials/592.md) — `feature/page-traps` at `1fc04ddc`.** Nothing declared. Seven boots.

**[578 · Page traps behind their first review: a page that comes back, an older translation, system calls](trials/578.md) — `feature/page-traps` at `e9ec921b`.** Nothing declared. Seven boots with three new parts.

**[575 · Page traps: interrupts between a hit and its instruction, and a count of what ran unseen](trials/575.md) — `feature/page-traps` at `9fadff2f`.** Nothing declared. Seven boots. The case that trial 574 did not reach came up.

**[574 · More breakpoints than debug registers: the first boots of page traps](trials/574.md) — `feature/page-traps` at `144644e5`.** Nothing declared. Seven boots, two of them negatives.

**[606 · Windows works, restarts and is reset above the hypervisor's own IOMMU, with its update installer locked](trials/606.md) — `feature/own-iommu-windows` at `08f584c3`.** Declared. Four sessions, all as declared.

**[600 · The guest does not find the hypervisor's IOMMU, and no disk writes to the hypervisor, on the merged revision](trials/600.md) — `feature/own-iommu-windows` at `08f584c3`.** The fixture and the two negatives of trial 570 with new images. Five boots as declared.

**[601 · The images of trial 600 for the first time](trials/601.md) — `feature/own-iommu-windows` at `08f584c3`.** Nothing declared. Five boots, all as the plan of trial 600 says.

**[589 · No verdict: Windows works above the hypervisor's own IOMMU, but switches its update installer on again](trials/589.md) — `feature/own-iommu-windows` at `08f584c3`.** Declared. Two complete runs, and in both only the point about the installer did not hold. The course is given up.

**[599 · Windows restarts and is reset above the hypervisor's own IOMMU, with updates held off](trials/599.md) — `feature/own-iommu-windows`, images of `1ee2c4e9`.** Nothing declared. Four sessions, each to its end. Two rules of the runner did not fit, so by them it is not good.

**[596 · In a shutdown with an update in work Windows goes on working above the hypervisor, with its own IOMMU and without](trials/596.md) — images of trials 549 and 588.** Nothing declared. Three arms. By the rules written before, the times of two of them cannot be used.

**[588 · Windows works above the hypervisor's own IOMMU, but does not come behind its restart](trials/588.md) — `feature/own-iommu-windows` at `1ee2c4e9`.** Nothing declared. The course gave up while Windows was getting ready.

**[577 · Windows ends itself in x2APIC mode when no IOMMU is listed, also without a hypervisor](trials/577.md) — `feature/own-iommu-windows` at `b82536be`.** Nothing declared. Seven sessions. In xAPIC mode Windows reaches its logon above the hypervisor's own unit.

**[571 · The first Windows above the hypervisor's own IOMMU does not reach its logon](trials/571.md) — `feature/own-iommu-windows` at `b82536be`.** Nothing declared. Trial 577 has the cause.

**[598 · The time outside the guest on the merged revision: ten boots as declared](trials/598.md) — `feature/dark-report` at `2ecda44f`.** The fixtures of trial 591 with 1, 2 and 4 processors, and its two negatives with 2 and 4. As declared.

**[591 · The fixtures check the time outside the guest, and two negatives fail as they should](trials/591.md) — `feature/dark-report` at `6fe5ec76`.** Nothing declared. Twelve boots with 1, 2 and 4 processors. With one processor the negatives show nothing.

**[590 · Windows stands still for 73 to 95 ms on one processor, and no single exit made it](trials/590.md) — `feature/dark-report` at `b879f790`.** Nothing declared. Six boots. The 306 ms of trial 566 did not come again.

**[587 · Three boots of trial 585 again, with the planned processors](trials/587.md) — `feature/dark-report` at `b879f790`.** Nothing declared. All three ended well.

**[585 · `processors` tells how long a processor was outside the guest: three of five boots had the wrong processors](trials/585.md) — `feature/dark-report` at `b879f790`.** Nothing declared. Two series had changed each other's settings.

**[584 · Does the hypervisor hold a processor when Windows stands still? The witness did not reach Windows](trials/584.md) — `feature/dark-report` at `b879f790`.** Nothing declared. No answer.

**[583 · The delivery fixture with 2, 8 and 24 processors](trials/583.md) — `feature/many-processors` at `c8bea09b`.** With a test guest that repeats a lost STARTUP. No start needed it here. Three boots as declared.

**[586 · A repeated STARTUP starts a processor, with 32 of them](trials/586.md) — `feature/many-processors` at `c8bea09b`.** Nothing declared. One of 93 starts got a third STARTUP and came.

**[582 · A test guest that repeats a lost STARTUP: two of five boots had the wrong processors](trials/582.md) — `feature/many-processors` at `c8bea09b`.** Nothing declared. Two series had changed each other's settings.

**[581 · Windows above the plain image with 8, 16 and 24 processors](trials/581.md) — `main` at `babfb7ec`.** Nothing declared. Six sessions, three of them without the hypervisor, all to their end.

**[580 · The in-place images with 16, 24 and 32 processors](trials/580.md) — images of trials 537, 552 and 556, and the smallest fixture.** Nothing declared. Twelve of thirteen boots good. With 32 a processor did not start again, and the delivery fixture stopped.

**[569 · Code that the disk writes into a program, tracked in Windows](trials/569.md) — `feature/track-device` at `aa5508f8`.** Every content of a page that the disk or a processor rewrites arrives byte for byte. Both boots as declared.

**[573 · The look program asks what the loader asks about the IOMMU](trials/573.md) — `feature/own-iommu-start` at `6fac2874`.** The lines of trial 558 again. As declared.

**[570 · No device writes into the hypervisor](trials/570.md) — `feature/own-iommu-start` at `6fac2874`.** The hypervisor takes an emulated IOMMU, and two disk controllers are held back. Two negatives. Five boots as declared.

**[565 · Code that the disk writes, tracked in Windows: an ssh service that does not answer](trials/565.md) — `feature/track-device` at `aa5508f8`.** One boot as declared, one not: a test program never started.

**[562 · Code that the disk writes, tracked in Windows: one of two boots says nothing](trials/562.md) — `feature/track-device` at `21d69b76`.** One boot as declared, one not, for the same reason as in 565.

**[561 · The benchmark without the hypervisor and above it in place](trials/561.md) — `main` at `babfb7ec`.** Ten boots, 32 rows: 16 slower, none faster, 16 unresolved. Seven rows that enter the Windows kernel take 4 to 14 times as long on this bench; reading the clock, CPUID, computing and access to mapped memory lie between 0.98 and 1.04. As declared.

**[556 · Does an interrupted event arrive once, with the answer on the screen](trials/556.md) — `feature/real-pc-steps` at `6f078afe`.** Ten kinds of events, up to eight processors, three negatives, and one machine without a serial port. As declared.

**[559 · Code that a device writes into a page that has run](trials/559.md) — `feature/track-device` at `241f47ef`.** Found by comparing, on one and four processors; each page in a copy of a process is read twice. Thirteen boots as declared.

**[558 · The look program behind the network link](trials/558.md) — `feature/look-stops` joined with main, at `285445a1`.** The same image as in 557, with the right lines. As declared.

**[557 · The look program behind the network link: my declaration was wrong](trials/557.md) — `feature/look-stops` joined with main, at `285445a1`.** A port with I/O ports is no refusal any more. Not as declared; the program was right.

**[552 · The look program waits at its stops with the serial card too](trials/552.md) — `feature/look-stops` at `38484e77`.** The lines of trial 528 again, without and with an emulated IOMMU. As declared; this machine has no serial card.

**[550 · Orders over a network port that Windows does not see](trials/550.md) — `feature/link-seam` at `e8a22e3e`.** Windows runs above the hypervisor while another PC gives orders over a card that is not in Windows' list. As declared.

**[549 · The first Windows above the hypervisor, rehearsed again](trials/549.md) — `main` at `babfb7ec`.** Four sessions in the order of a real PC, with the refusal among them. As declared.

**[546 · The first Windows above the hypervisor, rehearsed: the host's disk stood still](trials/546.md) — `main` at `babfb7ec`.** Windows gave up the disk of its virtual machine at the shutdown. Not as declared; the host was the reason.

**[545 · Windows and the hidden network port: a program was cut off](trials/545.md) — `feature/link-seam` at `e8a22e3e`.** Not as declared: the course shut Windows down under a program that was still running.

**[538 · Orders over a network port that the guest does not have](trials/538.md) — `feature/link-seam` at `e8a22e3e`.** Forged and old packets are dropped, and the guest does not reach the port. Thirteen boots as declared.

**[537 · The measuring image, built from today's hypervisor](trials/537.md) — `main` at `683415e1`.** The course of trial 460 with the image of today. Four boots as declared.

**[534 · A Windows that starts only from our write-protected medium](trials/534.md) — `feature/link-alone` at `218ee9e1`.** With the hypervisor beneath it, or not at all. As declared, and the way back works.

**[529 · The look program in front of Windows, with its questions about the IOMMU](trials/529.md) — `feature/look-iommu` at `32d148aa`.** Windows starts behind it as without it. As declared.

**[528 · The look program asks about the IOMMU](trials/528.md) — `feature/look-iommu` at `32d148aa`.** With and without an emulated one. Two boots as declared.

**[527 · A refusal that never starts Windows](trials/527.md) — `feature/link-alone` at `adb67f3b`.** Whatever else could start a system is found and named, and the machine stays. Twenty boots as declared.

**[523 · The hypervisor's own network port: a driver for the Intel 82574L](trials/523.md) — `feature/link-card` at `367e4de6`.** Every packet comes back, and what is spoilt on purpose is found. Four boots as declared.

**[509 · A program of Windows as it was at one moment](trials/509.md) — `feature/inplace-copy` at `a61675e6`.** A whole process in one hold, and no copy torn while the program writes. Two boots as declared.

**[508 · A program of Windows at one moment, and a line that was cut too soon](trials/508.md) — `feature/inplace-copy` at `50167412`.** Not as declared: the copies are right, but the course stopped the machine before the last answer had come.

**[507 · The copy of a process, behind the review](trials/507.md) — `feature/inplace-copy` at `50167412`.** Ten boots as declared.

**[505 · The check of the network port in front of Windows](trials/505.md) — `feature/look-admit` at `40a26856`.** Windows starts behind the program with the same settings. As declared.

**[504 · Would the loader take this machine's network port?](trials/504.md) — `feature/look-admit` at `40a26856`.** The look program runs the loader's own check. Two boots as declared.

**[500 · A process as it was at one moment](trials/500.md) — `feature/inplace-copy` at `e21fcc76`.** None of 400 copies on two and four processors is torn while others keep changing the pages. Ten boots as declared.

**[496 · Windows and the closed device, with the power-off seen](trials/496.md) — `feature/link-hide` at `40fd2b6a`.** One PCI function of 47 is missing, the closed one. A machine that Windows wants to switch off is held. As declared.

**[495 · The closed device, at the commit that is merged](trials/495.md) — `feature/link-hide` at `40fd2b6a`.** Eleven boots as declared.

**[491 · Windows does not find the closed device](trials/491.md) — `feature/link-hide` at `593e24c9`.** A driver of ours finds 46 of 47 PCI functions on two ways; the closed one is missing and nothing else differs. As declared.

**[490 · The closed device, behind the review](trials/490.md) — `feature/link-hide` at `593e24c9`.** Eight boots as declared.

**[489 · What a program unpacks in Windows, on the analyst's PC](trials/489.md) — `feature/inplace-track` at `b06d933b`.** Both layers of the watched copy arrive byte for byte, none of the other copy. Two boots as declared.

**[486 · No layer is hidden by writing often](trials/486.md) — `feature/inplace-track` at `68510707`.** The packer again, behind two rounds of review. Seven boots as declared.

**[483 · A device that the guest neither reaches nor finds](trials/483.md) — `feature/link-hide` at `631b4293`.** Closed on every way that is known, with nine images that try the ways. Seventeen boots as declared.

**[479 · Each layer of a packer, copied before it runs](trials/479.md) — `feature/inplace-track` at `e2521936`.** Not as declared: the plan of five boots wanted lines that the image does not print. The review found a way to hide a layer.

**[478 · The look program, joined with main](trials/478.md) — `feature/look-link` at `8cf59f23`.** Two boots as declared.

**[477 · The look program in front of Windows](trials/477.md) — `feature/look-link` at `e606a60a`.** The program gives the screen back as it was, and Windows starts behind it with the same settings. As declared.

**[476 · The rehearsal that was cut off](trials/476.md) — `feature/look-link` at `e606a60a`.** Not as declared: the driver gave up while the program was still in its second run.

**[475 · The look program stops at a full screen](trials/475.md) — `feature/look-link` at `e606a60a`.** Two boots as declared.

**[474 · Two copies of one program, and only one is watched](trials/474.md) — `feature/inplace-views` at `3d8e1837`.** In Windows on four processors the breakpoint of the watched copy had 86 and 89 hits, none of them from the other copy. Two boots as declared.

**[473 · A memory map for one process, with the plan put right](trials/473.md) — `feature/inplace-views` at `3d8e1837`.** Ten boots as declared.

**[472 · What decides about the network port, on one screen](trials/472.md) — `feature/look-link` at `c4024221`.** The program that only reads a machine says whether a network port could belong to the hypervisor. Two boots as declared.

**[470 · A memory map for one process, and a plan that forbade what it asked for](trials/470.md) — `feature/inplace-views` at `31f554f4`.** Not as declared: nine of ten boots are. The plan of the first forbade a line that the new phase has to print.

**[469 · A probe: does a program ever run where it must not?](trials/469.md) — `feature/inplace-views` at `ca54c49b`.** Not once in seven phases on one, two and four processors. The design of the next step stands.

**[468 · Watched from outside, left alone, and found again](trials/468.md) — `feature/inplace-orders` at `4fc48751`.** Three sessions without help from inside; the breakpoint went on while nobody was connected. Two boots as declared.

**[467 · Orders again, and a hypervisor that listens until it is told not to](trials/467.md) — `feature/inplace-orders` at `4fc48751`.** Seven boots as declared.

**[466 · A program in Windows, watched from another machine's end of the line](trials/466.md) — `feature/inplace-orders` at `3ed6f2f7`. Not as declared.** Found, breakpoint set, records read, in both boots. In one the second session never began.

**[465 · Orders to the hypervisor over a serial line](trials/465.md) — `feature/inplace-orders` at `3ed6f2f7`.** Seven boots as declared.

**[464 · The breakpoint in a Windows program, after the review](trials/464.md) — `feature/inplace-breakpoint` at `6de760e2`.** The state that was merged. Two boots as declared.

**[463 · The breakpoint after its review, with requests in the middle](trials/463.md) — `feature/inplace-breakpoint` at `6de760e2`.** Seven boots as declared.

**[462 · A breakpoint in a program beneath Windows](trials/462.md) — `feature/inplace-breakpoint` at `0806594a`.** 90,000 calls on nine threads, each one hit. Two boots as declared.

**[461 · A breakpoint that the watched program does not see](trials/461.md) — `feature/inplace-breakpoint` at `0806594a`.** Twelve phases on one, two and four processors, and four faults that stop by name.

**[460 · The measuring image shows its result on one screen](trials/460.md) — `feature/inplace-cost-2` at `5c0e2fa0`.** Four boots as declared, one judged by pictures.

**[459 · Which steps of a kernel's entry get slower, one by one](trials/459.md) — `feature/inplace-cost-2` at `343b7080`.** Exceptions about 60 times, reads of a model register about 28 times, without an exit of ours.

**[458 · What the open interrupt page changes, a cohort on four processors](trials/458.md) — none, `55db2a24`, `738d7003`.** The exits are gone. The times change little on this bench: kernel entries stay 13.6 times as long, without an exit of ours.

**[457 · Half an hour of load and three restarts with the open page](trials/457.md) — `feature/inplace-apic-page` at `738d7003`.** 5,825 exits behind the load, where it was 5.9 million.

**[456 · Ten starts of Windows with the open page](trials/456.md) — `feature/inplace-apic-page` at `738d7003`.** Ten of ten as declared.

**[455 · The same image with one processor](trials/455.md) — `feature/inplace-apic-page` at `738d7003`.** Windows, as declared.

**[454 · Windows on four processors writes the interrupt page itself](trials/454.md) — `feature/inplace-apic-page` at `738d7003`.** About 1,100 exits on three of the processors a minute behind the logon, where it was 113,000 and more.

**[453 · The open page again, eight processors five times](trials/453.md) — `feature/inplace-apic-page` at `738d7003`.** 19 boots as declared.

**[452 · Windows on four processors with the joined code](trials/452.md) — `feature/inplace-admission` at `55db2a24`.** The state that was merged. Two boots as declared.

**[451 · The interrupted delivery on the joined code](trials/451.md) — `feature/inplace-admission` at `55db2a24`.** With a corrected plan. As declared.

**[450 · Windows with the joined code, not started](trials/450.md) — `feature/inplace-admission` at `55db2a24`. No boot.** It depended on 446.

**[449 · The restart after a stop, beneath a running Windows](trials/449.md) — `feature/inplace-admission` at `55db2a24`.** As declared.

**[448 · The restart after a stop, on the joined code](trials/448.md) — `feature/inplace-admission` at `55db2a24`.** Four boots as declared.

**[447 · The look program for the real test PC](trials/447.md) — `feature/inplace-admission` at `55db2a24`.** Both boots as declared.

**[446 · The joined code, and a plan that was behind it](trials/446.md) — `feature/inplace-admission` at `55db2a24`. Not as declared.** The boots end as they should; three declared lines had an old form.

**[445 · Two refusals, early and late](trials/445.md) — `feature/inplace-admission` at `55db2a24`.** Both boots as declared.

**[444 · A machine that restarts by itself after a stop](trials/444.md) — `feature/inplace-admission` at `45616b3c`.** Four boots as declared.

**[443 · Windows on four processors, with the repaired delivery](trials/443.md) — `fix/inplace-delivery` at `1551554a`.** The state that was merged. Two boots as declared.

**[442 · The delivery of an interrupt, on the final commit](trials/442.md) — `fix/inplace-delivery` at `1551554a`.** Three boots as declared.

**[441 · An exit in the middle of a software interrupt](trials/441.md) — `fix/inplace-delivery` at `a6b6086a`.** The instruction runs again, where the hypervisor stopped before.

**[440 · The same image with one processor, not started](trials/440.md) — `feature/inplace-apic-page` at `a52e46d3`. No boot.** It depended on 438.

**[439 · Windows on four processors with the open page, not started](trials/439.md) — `feature/inplace-apic-page` at `a52e46d3`. No boot.** It depended on 438.

**[438 · The guest writes the page of the interrupt controller itself](trials/438.md) — `feature/inplace-apic-page` at `a52e46d3`. Not as declared.** A thousand writes cost no exit any more. Two faults of the fixture and one of the bench.

**[437 · What a program in Windows sees of the hypervisor](trials/437.md) — `feature/inventory` at `a7bf6668`.** Forty of about 1,600 facts differ, from seven causes, one of them still open.

**[436 · The loader refuses, and Windows starts as if nothing had been](trials/436.md) — `feature/inplace-admission` at `10a80bdc`.** Same boot entries, same view of the machine.

**[435 · Windows on four processors, with a loader that asks more](trials/435.md) — `feature/inplace-admission` at `10a80bdc`.** Two boots as declared.

**[434 · Nine refusals before the machine is taken](trials/434.md) — `feature/inplace-admission` at `10a80bdc`.** Each by its own name, none in guest mode.

**[433 · Nothing changed where nothing had to](trials/433.md) — `feature/inplace-admission` at `10a80bdc`.** Ten boots as declared.

**[432 · The look program says whether the hypervisor would go](trials/432.md) — `feature/inplace-admission` at `10a80bdc`.** On the bench it says yes.

**[431 · A first look at what a program in Windows sees, and a comparison that let too much pass](trials/431.md) — `feature/inventory` at `ac5b2777`.** Repaired and done again in 437.

**[430 · Windows on four processors with the plain image](trials/430.md) — `feature/inplace-card` at `b2d1f257`.** The state that was merged. Two boots as declared.

**[429 · The look program with the registers of the I/O traps](trials/429.md) — `feature/inplace-card` at `b2d1f257`.** The image for the real test PC.

**[428 · Windows on four processors does not find the hidden device](trials/428.md) — `feature/inplace-card` at `b2d1f257`.** As declared.

**[427 · The hidden device again, with everything joined](trials/427.md) — `feature/inplace-card` at `b2d1f257`.** Four boots as declared.

**[426 · The same image with one processor](trials/426.md) — `feature/inplace-smp` at `76cd682f`.** Windows, as declared.

**[425 · Windows on four processors, on its own disk](trials/425.md) — `feature/inplace-smp` at `76cd682f`.** The state that was merged. Two boots as declared.

**[424 · The repaired code for all processors](trials/424.md) — `feature/inplace-smp` at `76cd682f`.** One to eight processors, and fourteen faults that stop by name.

**[423 · Windows does not find the hidden device](trials/423.md) — `feature/inplace-card` at `c36243d9`.** Its device list lacks the sound device and nothing else.

**[422 · A device that the guest cannot find](trials/422.md) — `feature/inplace-card` at `c36243d9`.** Preparation for the serial card of the real test PC.

**[421 · Ten starts of Windows on four processors](trials/421.md) — `feature/inplace-smp` at `e623c378`.** Ten of ten as declared.

**[420 · The guest for all processors beneath the hypervisor](trials/420.md) — `feature/inplace-smp` at `e623c378`.** Two, four and eight processors, and two faults that stop by name.

**[419 · Half an hour of load and three restarts on four processors](trials/419.md) — `feature/inplace-smp` at `778666ac`.** Windows, as declared. The exits of the interrupt controller's page are the next step.

**[418 · The page check bites now](trials/418.md) — `feature/inplace-fixture-smp` at `538a3096`.** Asked through memory, the old page is there; the image without INVLPG is caught.

**[417 · Two processors write memory types at the same time](trials/417.md) — `feature/inplace-fixture-smp` at `b0b72901`.** Three boots as declared.

**[416 · One page of another memory type, under load](trials/416.md) — `feature/inplace-fixture-smp` at `d25e1e41`.** Three boots as declared.

**[415 · Shared memory and a silent end, and a check that did not bite](trials/415.md) — `feature/inplace-fixture-smp` at `20a1bc75`. Not as declared.** The missing INVLPG was not noticed.

**[414 · A guest that starts all processors and lets them talk, alone first](trials/414.md) — `feature/inplace-fixture-smp` at `dfe0a6a3`.** The test guest passes without the hypervisor, so that a failure beneath it is the hypervisor's.

**[413 · 27 rounds of load on four processors, and a bench that asked at the wrong door](trials/413.md) — `feature/inplace-smp` at `778666ac`. Not as declared.** Windows was fine; the bench took an old address.

**[412 · Windows on eight processors](trials/412.md) — `feature/inplace-smp` at `778666ac`.** Eight cores of one package. With eight packages Windows uses four, also without the hypervisor.

**[411 · Eight processors, a second start of each, and four faults that stop by name](trials/411.md) — `feature/inplace-smp` at `89231ac9`.** Eight boots as declared.

**[410 · Windows uses four of eight processors](trials/410.md) — `feature/inplace-smp` at `778666ac`. Not as declared.** Each virtual processor was a package of its own; nothing stopped.

**[409 · Windows on four processors](trials/409.md) — `feature/inplace-smp` at `778666ac`.** As declared.

**[408 · Windows on two processors beneath the in-place form](trials/408.md) — `feature/inplace-smp` at `778666ac`.** At the first boot. Windows clears the enable bit of the MTRRs on the way, as foreseen.

**[407 · A second processor beneath the in-place form](trials/407.md) — `feature/inplace-smp` at `778666ac`.** At the first boot.

**[406 · Windows on one processor, on the changed image](trials/406.md) — `feature/inplace-look` at `e24c80ea`.** Two boots as declared.

**[405 · No boot: the preparation hung](trials/405.md) — `feature/inplace-look` at `e24c80ea`. Not as declared.** A copy over the network took too long; nothing was started.

**[404 · The repaired look program in front of Windows](trials/404.md) — `feature/inplace-look` at `e24c80ea`.** Windows follows by itself and its boot settings are the same.

**[403 · The fixture with a feature bit that a real processor reports](trials/403.md) — `feature/inplace-look` at `e24c80ea`.** The admission knows bit 11 of the SVM feature word now and refuses any other unknown bit. Ten boots as declared.

**[402 · The look program after its review](trials/402.md) — `feature/inplace-look` at `e24c80ea`.** Four faults that the bench had not shown are repaired. This is the image for the real PC.

**[401 · The look program changes no boot setting](trials/401.md) — `feature/inplace-look` at `ea272205`.** Three starts of Windows, without, without and with it: the same entries in the same order.

**[400 · The boot settings differ by an identifier](trials/400.md) — `feature/inplace-look` at `ea272205`. Not as declared.** Windows gives one firmware entry a new identifier at each start; 401 shows that.

**[399 · The look program in front of Windows: seen, but not answered](trials/399.md) — `feature/inplace-look` at `ea272205`. Not as declared.** The pictures show the program and then the desktop. The bench asked at an old address.

**[398 · The fixture on a log that keeps its divisor](trials/398.md) — `feature/inplace-look` at `ea272205`.** Ten boots as declared.

**[397 · A program that only looks, for a real PC](trials/397.md) — `feature/inplace-look` at `ea272205`.** It prints what a machine is and which of the hypervisor's conditions it meets, takes nothing over, and returns.

**[396 · An INIT that the hypervisor caught can be given back](trials/396.md) — `probe/inplace-init` at `0b1243db`.** Eight cases, ten rounds each, for the start of further processors. A STARTUP that comes before the INIT is taken is lost.

**[395 · Windows restarts itself, works for half an hour and switches off](trials/395.md) — `feature/inplace` at `77f07423`.** Three restarts, 61 rounds of load and a shutdown, one processor. Every exit over the load was one of our own requests.

**[394 · Windows on the in-place form, twice as declared](trials/394.md) — `feature/inplace-uart` at `77f07423`.** Windows 10 on one processor, the log complete, no exit from the logon on but our own requests.

**[393 · Single instructions before and behind the entry: the write of SPEC_CTRL is what costs](trials/393.md) — `feature/inplace-cost` at `f7285a5c`. Not as declared by one line.** 213 cycles before, 3,391 behind, with no exit to the hypervisor: the layer below takes the time. The clock, CR3 and INVLPG cost the same.

**[392 · The first setting for the closed port does nothing, the second one works](trials/392.md) — `feature/inplace-uart` at `77f07423`. Not as declared.** Windows was asked for the power state of the port.

**[391 · Windows accepts the port and powers it down](trials/391.md) — `feature/inplace-uart` at `77f07423`. Not as declared.** COM1 works in Windows, and closed it is switched off together with the hypervisor's log. The log counts what it lost and comes back by itself.

**[390 · The hidden log port answers as a serial port](trials/390.md) — `feature/inplace-uart` at `77f07423`.** Ten boots as declared, with a new negative image.

**[389 · Where the in-place form is slower: every entry of the Windows kernel, without an exit](trials/389.md) — `feature/inplace` at `ccddfcb0`.** CPUID, the clock and memory cost the same in both arms. 28 workloads ran without one exit but the program's own requests.

**[388 · The matched arm: the slower start belongs to the hypervisor arm](trials/388.md) — no image.** The VM of trials 386 and 387 without the hypervisor. Its start is quicker, and exits do not explain the difference.

**[387 · Windows reaches its desktop on the in-place form](trials/387.md) — `feature/inplace` at `ccddfcb0`.** Windows 10 starts from its own boot manager on one processor and names no hypervisor. No exit from the logon on but those of our own requests. The hidden log port made Windows give the port up, so the log went silent.

**[386 · Windows starts on the in-place form, and the log goes silent](trials/386.md) — `feature/inplace` at `ccddfcb0`. Not as declared.** The first operating system on the in-place form. Nothing stops, but the wire lines do not come.

**[385 · The fixture again, on the loader that starts Windows](trials/385.md) — `feature/inplace` at `ccddfcb0`.** One boot, as declared.

**[384 · The in-place form passes its fixture](trials/384.md) — `feature/inplace` at `d727042c`.** Nine boots as declared: the fixture finds nothing changed but virtualization switched off, and eight faulty images stop by name.

**[383 · A running machine is taken in place for the first time](trials/383.md) — `feature/inplace` at `824b403c`. Five of nine as declared.** The entry works. One register that the processor does not offer answered differently.

**[382 · Three looks before a running machine is taken in place](trials/382.md) — `probe/inplace-looks` at `cddc7cd0`. Two of four boots as declared; the rule for the log was too narrow for the other two.** A guest gets the machine's own interrupts without a loss, and VMware offers an AMD IOMMU.

**[381 · The benchmark on four virtual processors before the change of form](trials/381.md) — round 4 at `0ab760a0`. All boots as declared.** The pair that stopped in 378 is valid, and the image with a late clock is refused. The starting value for the work on exits.

**[380 · A guest may change the mode of a running APIC timer](trials/380.md) — `fix/apic-timer-mode` at `e3af61b8`. All three boots as declared.** Without the repair the fixture stops as Windows did in 378.

**[379 · Five questions to VMware before the hidden breakpoints](trials/379.md) — `probe/analysis-looks` at `b7dad489`. All three boots as declared.** A breakpoint resumed with `RF` hits once, and the board needs a flush when it changes a translation. VMware offers no address masks.

**[378 · Windows changes the mode of a running timer, and the board stops](trials/378.md) — round 4 at `765d1ebb`. Not as declared, ended after one boot on the board.** The model of the APIC refused a store that the manual allows. 380 has the repair.

**[377 · Several processors by default: the closing series](trials/377.md) — round 4 at `765d1ebb`. All 21 boots as declared.** Ten of ten Windows boots on one, two and four processors.

**[376 · Round 4 on one tree](trials/376.md) — the joint tree at `d9d7af9a`. All twelve boots as declared.** Windows on four virtual processors restarts, switches off, and gets the exceptions of a processor without virtualization.

**[375 · A program without rights at VMware's two ports](trials/375.md) — `main` at `6723b1b1` and round 5's first part at `af111740`. All three boots as declared.** No such access reaches our code, and the program gets `#GP`.

**[374 · Three small repairs in the event fixture](trials/374.md) — round 5's first part at `af111740`. Both boots as declared.** Page-table walks on executed pages, INVPCID and the permission for a port.

**[373 · More of the machine's instructions for Windows](trials/373.md) — `feature/cpu-identity-4` at `611212eb`. All six boots as declared.** AES, SHA, GFNI, BMI1, BMI2, ADX, RDRAND and others give the right results on one virtual processor and on four.

**[372 · Eight and sixteen virtual processors](trials/372.md) — the joint tree of round 3 at `96f9dcd`. A look, no claim.** Windows runs on eight in one boot. On sixteen it does not reach its logon, because the board drops the interrupt of its disk.

**[371 · Restart and SVM instructions on the first joint tree of round 4](trials/371.md) — at `7f2e7de3`. All seven fixture boots as declared.** Restart and power-off beside several processors by default.

**[370 · A page-table walk on a page that the guest has executed](trials/370.md) — `fix/walk-on-exec-page` at `5f7a10de`. All three boots as declared.** Without the repair the board stops, with it the walk is served.

**[369 · Why Windows did not restart in trial 363](trials/369.md) — draft #531 at `eafb7ea`. As declared.** The same image and disk, but `shutdown` with `/f`: Windows restarts.

**[368 · Round 3 in Windows](trials/368.md) — the joint tree at `96f9dcd`. All twelve boots as declared, two of them judged by hand.** #536, #530, #548, #549 and #539 together, on one virtual processor and on four.

**[367 · Windows restarts and switches off on the board](trials/367.md) — draft #531 at `eafb7ea`. All four boots as declared.** With one virtual processor and with four.

**[366 · How often the stress fixture sees its rare case](trials/366.md) — the joint tree of round 3 at `96f9dcd`. All twelve boots as declared.** A boot of trial 365 did not show the case. It was chance: with the forced exit and without, each of the twelve shows it.

**[365 · The joint tree of round 3](trials/365.md) — at `96f9dcd`. Seven of eight fixture boots as declared, and the first Windows boot; the second was cut off from outside.** The eighth fixture showed nothing about its rare case; 366 does.

**[364 · The instructions of virtualization in a program inside Windows](trials/364.md) — draft #545 at `87aa45d`. As declared.** Each of the seven gives a program the exception of a processor on which virtualization is off.

**[363 · Windows is told to restart on the board, and does not ask for it](trials/363.md) — draft #531 at `eafb7ea`. Not as declared, ended after one boot of eight.** The board was never asked. The script may have been held up by open programs.

**[362 · Instructions of virtualization raise the exception of a processor without it](trials/362.md) — draft #545 at `87aa45d`. Both fixture boots as declared.** `CLGI` in a user mode program gives `#UD`.

**[361 · Restart and power-off by the guest, after the review](trials/361.md) — draft #531 at `eafb7ea`. All five fixture boots as declared.** Each of the four ways of a restart starts the board again, and the power-off switches it off.

**[360 · Windows sees the machine's processor family](trials/360.md) — draft #539 at `7708c2c`. All five boots as declared.** Family, model and stepping are those that Windows shows without the board. The L3 cache is still missing.

**[359 · With the real processor family Windows asks for one register more, and does not start](trials/359.md) — draft #539 at `df978c6`. Not as declared, ended after one boot.** The board refuses a read of `C001_1029h` and names it in the log. The disk of the boot was thrown away.

**[358 · What Windows writes on the board reaches the drive](trials/358.md) — draft #530 at `91d94f2`. All four boots as declared.** The same Windows without the board reads 37 MiB back and finds no wrong sector.

**[357 · Windows on the disk branch](trials/357.md) — draft #530 at `91d94f2`. All eight boots as declared.** With a build word flushes of the guest reach the drive and come back.

**[356 · The board's topology in Windows, the kept boots](trials/356.md) — draft #539 at `9b33f03`. One boot as declared, one never started.** The step before it ran out of time on a loaded host.

**[355 · Hardware breakpoints inside Windows, on the merged commit](trials/355.md) — draft #526 at `72c7234`. Both boots as declared.** On one processor and on four, with the forced exit, the program sees the same stops as without the hypervisor.

**[354 · First boots of the disk branch, stopped after an error in running the bench](trials/354.md) — draft #530 at `91d94f2`. Three of four fixture boots as declared; the Windows part does not count.** The fourth fixture boot was declared wrongly. The one Windows boot ran with the logon script of trial 353.

**[353 · Windows sees the topology of the board](trials/353.md) — draft #539 at `9b33f03`. Four of five boots as declared.** Windows shows one processor with four cores. One kept boot was disturbed by trial 354.

**[352 · Windows on images that have the forced exit by default](trials/352.md) — draft #536 at `16f59e7`. All four boots as declared.** The planted fault of the clock still shows.

**[351 · Windows sees the machine's processor name](trials/351.md) — draft #539 at `30cc1ba`. Both boots as declared.** Before, the board showed an empty name.

**[350 · A waiting program on one core, without and with the forced exit](trials/350.md) — draft #534 at `588f9c4`. Both boots as declared.** Without the forced exit a sleep of 1 ms does not end within 1 s while another thread waits for it in a loop; with it it does.

**[349 · The benchmark program for several cores, with one core](trials/349.md) — draft #513 at `92f339b`. As declared.** The program for guests with several processors gives a valid report with one, and all 25 judged rows are within their limits.

**[348 · The register faults in the fixtures, together with the forced exit](trials/348.md) — draft #527 at `3c0b1d8`. All seven boots as declared.** The fault in real mode also arrives on a processor with a timer of its own.

**[347 · Hardware breakpoints in the fixtures, after the review](trials/347.md) — draft #526 at `72c7234`. All fifteen boots as declared.** Two cases name what the platform does, and the board goes on through a storm of debug exceptions.

**[346 · A program sets hardware breakpoints inside Windows](trials/346.md) — draft #526 at `ccaf7b2`. All three boots as declared.** The program sees the same stops with and without the hypervisor, on one processor and on four. `main` stopped at the first of them.

**[345 · Windows with the forced exit on two and four cores, after the repair](trials/345.md) — draft #523 at `73c8687`. All six boots as declared.** No timer interrupt is lost, hardly a forced exit comes early, and computing programs take turns on all four processors. Without the forced exit the same program stops Windows.

**[344 · The forced exit with one core after the repair](trials/344.md) — draft #523 at `73c8687`. Two of nine boots not as declared, without a sign of a defect.** No interrupt is lost, and the 28 stale interrupts of trial 335 are gone.

**[343 · The fixtures on four cores after the repair of the early exits](trials/343.md) — draft #523 at `73c8687`. All ten boots as declared.** The computing processors get their interrupts, and the planted faults still show.

**[342 · Restart and power-off by the guest](trials/342.md) — draft #531 at `1035e97`. One of five boots not as declared, for a line in its log.** On `main` a restart or shutdown ends in a stop or a hang. In the fixture four ways to restart and the power-off work.

**[341 · Hardware breakpoints of the guest](trials/341.md) — draft #526 at `ccaf7b2`. Two of fourteen boots not as declared, for one case of an older fixture.** All 19 breakpoint cases pass, and the board goes on through a storm of debug exceptions.

**[340 · A program's debug bits](trials/340.md) — #522 and #528 in the joint tree `bf623fd`. One of two boots not as declared: the crashed guest of `main` did not start again.** With the joint tree the same program runs up to the hardware breakpoint. The hang of trial 337 came from the missing forced exit.

**[338 · The early forced exits](trials/338.md) — draft #523 at `b9f7b54`. One of four boots not as declared.** After the repair no forced exit of the long run comes early, against 16,566 before.

**[337 · A normal program against the board](trials/337.md) — #522 and #528 in the joint tree `bf623fd`. Two of four boots not as declared.** On `main` a program without administrator rights ends the guest by a single step into a new page, and by a CPUID at the 4 GiB edge. With #522 the steps are right. In the case of the debug bits the guest stood still on both trees, most likely because these images have no forced exit.

**[336 · The register faults in the fixtures, with stricter cases](trials/336.md) — draft #527 at `c1e900f`. All six boots as declared.** An instruction that runs without the requested exit has a verdict of its own now.

**[335 · The forced exit with one core in the joint tree](trials/335.md) — #515 in `bf623fd`.** Nine fixtures and Windows, eleven boots as declared, after `main` changed its run loop and its register checks.

**[334 · Three more changes in one tree](trials/334.md) — #515, #522 and #528 as `bf623fd`.** Fifteen boots as declared: fixtures, the firmware, and Windows with one, two and four virtual processors.

**[333 · Computing programs on four cores](trials/333.md) — draft #523 at `ac2bdbe`.** Two threads on each processor only compute. Without the forced exit Windows stands still for the whole run, with it all four processors take turns. That answers what trial 330 left open.

**[332 · A normal program against the board, first attempt](trials/332.md).** Ended before a boot: one case expected a fault that VMware does not give in a virtual machine without the hypervisor.

**[331 · Illegal register writes in the fixtures](trials/331.md) — draft #527 at `f2b4c3c`. Four of six boots not as declared, for one of 18 cases.** VMware runs INVPCID although the board asks for the exit. The other cases pass, and so does a fault in the real mode of a processor that is being started.

**[330 · Windows on four cores with the forced exit](trials/330.md) — draft #523 at `ac2bdbe`. Not passed.** Windows runs and no timer interrupt is lost, but processors 1 to 3 have about 100 forced exits where the declaration asks for 200. The logs cannot say whether they computed too little or got their clock interrupts in another way.

**[329 · The repaired row between two cores](trials/329.md) — draft #513 at `92f339b`.** `tlb_remote_protect` now reaches the other processor: 0.53 of the exit 61h for each operation, about 0.5 declared.

**[328 · Windows on two cores, each with its own forced exit](trials/328.md) — draft #523 at `ac2bdbe`.** Both boots as declared. Most forced exits of processor 0 come before their deadline, twice as many as with one virtual processor; the cause is open.

**[327 · The forced exit on several virtual processors](trials/327.md) — draft #523 at `ac2bdbe`.** Each virtual processor has a timer of its own. Two processors compute at the same time in the fixture and each still gets its clock interrupts; the planted faults show as before. Ten boots as declared. No Windows yet.

**[326 · Single steps into a new page](trials/326.md) — draft #522 at `da5b070`.** A program in single steps could end the guest. The fixture shows the stop without the fix and none with it. Four boots as declared.

**[325 · Breakpoint registers](trials/325.md) — probe `a0813e2`.** VMware keeps DR0 to DR3 between the board and its guest. Two boots, the same 27 answers. It prepares hardware breakpoints for the guest, which stop the board today.

**[324 · Past 2^26 entries](trials/324.md) — #517 in the joint tree `599373b`.** `main` ends every run after 67,108,864 entries. Without that bound Windows goes on past 78 million.

**[323 · Four start and lifetime fixes together](trials/323.md) — #516, #517, #519 and #521 as `599373b`.** Fifteen boots as declared: fixtures, the firmware, and Windows with one, two and four virtual processors. Windows now starts with the right date.

**[322 · The forced exit in the benchmark, three pairs](trials/322.md) — `73c8687`, for draft #536. Not passed by its own rule.** Three rows lie outside their limits, a different one in each pair. No interrupt is lost, and the rows together stay below their limit.

**[321 · The benchmark on four cores](trials/321.md) and [320 · on two](trials/320.md) — draft #513 at `3b68f54`.** The first valid pairs of Windows on several virtual processors: all 36 rows run, the clocks agree, and no processor disturbs another one's registers. One new row does not measure what its name says. Counts only.

**[319 · The forced exit's benchmark pair](trials/319.md) — draft #515 at `b96610b`.** Not passed: one row of 25 is above its declared limit. The host was not quiet during that boot. The pair is repeated with stricter rules.

**[318 · Windows with the forced exit on a quiet host](trials/318.md) — draft #515 at `b96610b`.** The repeat of 315: both boots end as declared, and the guest's clock keeps time.

**[317 · The control pages lie in writeback memory](trials/317.md) — draft #516 at `8699d6b`.** The board now checks the memory type of the pages that VMRUN reads. Four boots of the firmware pass the check on this platform.

**[316 · Windows on four cores from its normal disk](trials/316.md) — #504 at `7623ae1`.** Thirteen declared boots end as declared. Windows runs on four virtual processors with every rule enforced, held for five minutes, and its own event log lists processors 0 to 3.

**[315 · Windows with the forced exit, not judged](trials/315.md) — draft #515 at `686097b`.** A disk command took 4.8 s on the loaded host, and the declared rule does not judge such a boot. The guest's clock kept time in it; the boot has to be repeated.

**[314 · The fixtures of the forced exit](trials/314.md) — draft #515 at `686097b`.** Nine declared boots end as declared.

**[313 · The repaired stress guest](trials/313.md) — #498 at `38d0a31`.** Fifteen declared boots end as declared, on four and on two processors. A lost single step is named in four boots; a lost last step, for which the guest was repaired, did not come up. Not shown: that every processor is flushed after a table change, which this platform does not tell apart.

**[312 · Windows on two processors from its normal disk](trials/312.md) — draft #499 at `850a6b2`.** Eleven declared boots end as declared. Windows reaches its logon script on three images that enforce every rule, holds for up to 300 s, and its own event log lists two processors for each start. Found on the way: the guest starts with the date of its last shutdown. Not shown: more than two processors.

**[311 · Firmware code admitted by content, the version for main](trials/311.md) — #506 at `76fda82`.** Eight declared boots end as declared, Windows with one vCPU on its normal disk among them. A store from outside into an admitted firmware image voids it; the firmware never made one. Not shown: an image that is loaded over an admitted one.

**[310 · The stress guest after its review](trials/310.md) — draft #498 at `0422d9c`.** Twelve of thirteen declared boots end as declared. Equal vectors, a sleeper across a table change and INIT to a halted processor pass on four and on two processors. One planted fault is found under another name, and a board that flushes only one neighbour cannot be told apart on this platform.

**[309 · Windows on two processors with every rule enforced](trials/309.md) — draft #499 at `84aaa6f`.** Eleven declared boots end as declared. Windows reaches its logon script on three images that enforce the limits of a processor start and check the firmware's DXE core at its new address, and holds for up to 300 s. Not shown: more than two processors, and the disk after a normal run.

**[307 · Firmware code admitted by content, second version](trials/307.md) — draft #506 at `377726b`.** Five of eight declared boots ran and end as declared. Windows did not run: the review asks for a change that replaces these images.

**[308 · A faster host test runner](trials/308.md) — draft #508 at `bd978a5`.** Independent host tests run at the same time: 46 s to 62 s in place of 273 s, with the same output.

**[306 · Windows with the forced exit keeps its clock](trials/306.md) — draft #489 at `f991a31`.** With the word, a computing Windows gets 50,524 forced exits between two receipts and its clocks agree. The control without it does not end as declared: the guest's performance counter goes backward twice, a defect of `main`. Not shown: several vCPUs.

**[305 · Forced exit on the new run loop](trials/305.md) — draft #489 at `f991a31`.** Nine declared boots end as declared, and a board that masks its own timer entry counts all six lost interrupts. Not shown: a forced exit that meets an injected event or an interrupt shadow.

**[304 · INIT to a running and to a halted vCPU](trials/304.md) — draft #498 at `2385034`.** Eight declared boots on four and on two processors end as declared; a board that keeps an old vector across INIT is caught. Not shown: the state an INIT must preserve.

**[303 · Firmware code admitted by content](trials/303.md) — draft #506 at `ddadf30`.** Nine declared boots end as declared. On `main` a DXE core with one changed byte fails its check and still runs to the boot manager; on the branch the same change stops the run before the core executes. Windows with one vCPU boots on three images of the branch. Not shown: the core at the address it has with several processors.

**[302 · Windows on four vCPUs, an observation](trials/302.md) — draft #499 at `d13ad4f`.** Two declared boots end as declared: Windows starts all three further vCPUs, reaches its logon script and holds for 60 s and 300 s. Not shown: an image that enforces its limits and checks the firmware's DXE core, and work on all four vCPUs.

**[301 · Injected events under a stream of kicks](trials/301.md) — draft #498 at `38909f4`.** Eight declared boots end as declared. 45,392 injected steps and NMIs arrive once each, and a kick had ended 314 of those entries. Not shown: external interrupts, faults with an error code, and a processor without an outer hypervisor.

**[300 · Windows on two vCPUs, an observation](trials/300.md) — draft #499 at `d13ad4f`.** Five declared boots end as declared. Windows starts its second processor with one page and no device access, reaches its logon script and holds for 300 s. Not shown: the same as in 302.

**[299 · Exits per operation on the run loop branch](trials/299.md) — draft #493 at `9745e0e`.** One benchmark pair on `main` and one on the change: all 25 judged rows are within the limits set before the run, and a board with a faulty TSC is refused. Not shown: the cost of an exit, and several vCPUs.

**[298 · The small guests with the resume flag change](trials/298.md) — draft #493 at `9745e0e`.** Fifteen declared boots end as declared, four of them on the event fixture and six on boards with four vCPUs. Not shown: an event injected at the same moment as a kick.

**[297 · Forced exits among events, counted anew](trials/297.md) — draft #489 at `0774920`.** Eight declared boots end as declared. A forced exit meets a single-stepped instruction 16 times in each of two boots, and no step is lost. Not shown: one directly behind an injected event, inside a delivery or in an interrupt shadow; the guest says so.

**[296 · The first code of a started vCPU](trials/296.md) — draft #499 at `4347465`.** Five declared boots end as declared: the fixture starts a vCPU on fresh pages, three forbidden starts are refused, and OVMF reaches its boot manager with two processors again. Not shown: the firmware or Windows on an image that enforces the limits.

**[295 · Windows with one vCPU on the run loop branch](trials/295.md) — draft #493 at `9745e0e`.** Three declared boots, `release`, `debug` and `release +boot +smp`, end as declared. Not shown: Windows on several vCPUs, and exit counts against `main`.

**[294 · The small guests on the run loop branch](trials/294.md) — draft #493 at `6d8f05d`.** Eleven of thirteen declared boots end as declared. The two others had images built without a word that their rule needs; two boots with the right images follow and meet it. Not shown: Windows on this revision.

**[293 · The stock firmware starts its second processor](trials/293.md) — draft #499 at `66a0a78`.** Three declared boots end as declared: on the observation image OVMF reaches its boot manager with two processors, twice. The boots also show that its DXE core is then admitted without the hash check, because it lies at another address. Not shown: an image that enforces the limits, and Windows.

**[292 · Four vCPUs at once](trials/292.md) — draft #498 at `abb3ee9`.** Seven declared boots end as declared: the stress guest passes four times, with 7,296 messages and 128 rounds of a race each, and three planted faults stop by their names. Not shown: an event injected at the same moment as a kick.

**[291 · Forced exits among events](trials/291.md) — draft #489 at `c51c9ed`.** Six of eight declared boots end as declared. The new guest `fexit-events` passes four of its five parts with the word `+forced-exit`; in the single-step part no forced exit met a step, and the guest says so. Not shown: a forced exit taken at an injected event or in an interrupt shadow, one that cuts a delivery, and Windows with the word. Corrected after publication.

**[290 · Windows on the board that accepts the resume flag](trials/290.md) — draft #496 at `5b30451`.** Three declared boots with one vCPU, `release`, `debug` and `release +boot +smp`, end as declared. Not shown: that Windows runs the changed path.

**[289 · The resume flag at instruction exits](trials/289.md) — draft #496 at `5b30451`.** The four new cases of the event fixture pass, and two images without the whole fix stop where declared. One line of the fixture was declared wrongly, and one boot gave no result because the host's drive stalled; a declared boot of the same image replaces it.

**[288 · The stock firmware on two processors](trials/288.md) — draft #493 at `3a29b4b`.** Four declared boots end as declared: with one processor an image with `+smp2` reaches the boot manager like the control; with two the run stops at the first instruction of the second vCPU, in real mode at `9F000h`. Not shown: anything the firmware does after it.

**[287 · Windows on the board with both CPU fixes](trials/287.md) — draft #492 at `5810877`, which contains #491.** Three declared boots with one vCPU, `release`, `debug` and `release +boot +smp`, end as declared. Not shown: that Windows runs one of the changed paths.

**[286 · Forced exit with `main` merged in](trials/286.md) — draft #489 at `8789519`.** Six declared boots end as declared. The event fixture passes with the word `+forced-exit`, but no forced exit happened in it. Not shown: a forced exit during the delivery of an event, and Windows with the word.

**[285 · CPU checks for MSR and debug register writes](trials/285.md) — drafts #491 at `9aafe73` and #492 at `5810877`.** Nine of ten declared boots end as declared. The board without the MSR checks was declared to stop with `INVALID VMCB` after an undefined PAT type; VMware nested SVM entered the guest instead, and the guest's two cases failed by name.

**[284 · First boots with one vCPU per processor](trials/284.md) — `feature/smp-loop` at `3a29b4b`.** Eight declared boots on two processors end as declared: the fixture guest passes four times on two vCPUs, a missing vCPU has no effect, and three planted faults stop by their names. Not shown: firmware or Windows on more than one vCPU.

**[283 · First boots of the forced exit](trials/283.md) — draft #489 at `ab4b202`.** Four declared boots end as declared: with the build word `+forced-exit` the guest's timer handler runs in a loop without exits, on both boots, and without the word it does not. With the guest's timer masked no exit is forced. Not shown: Windows with the word, and a forced exit during the delivery of an event.

**[282 · Boots of two fixes for what a guest program can do with `CPUID`](trials/282.md) — drafts #485 at `c1a5e0e` and #486 at `36045bc`.** Sixteen declared boots, six of them Windows, end as declared; the host was not kept as quiet as declared during several of the Windows boots. A single-stepped `CPUID`, `RDTSC` and `IN` each give one `#DB`, a `CPUID` after `MOV SS` completes, and leaf `80000001h` `EDX` repeats the nine flags it lacked. The two boards without the fixes fail by name. Not shown: that Windows ran one of the changed paths.

**[281 · Boots of the TSC offset probe](trials/281.md) — draft #483 at `b4825ec`.** Twelve declared boots, two rounds of six, end as declared: on the bench a cleared RDTSC intercept is honoured, the TSC offset is applied and the four processors' readings agree. The guest's timer handler did not run in a loop without exits. Not shown: a TSC ratio of exactly 1, `RDTSCP` and MSR 10h.

**[280 · Boots of the separate control-arena and VMCB pointers](trials/280.md) — draft #480 at `adf5ab5`.** Sixteen declared boots end as declared: the four fixture images agree with `main` and four Windows boots reach the receipt. No booted image has a VMCB outside the arena.

**[279 · Instructions the virtual CPU does not offer](trials/279.md) — draft #478 at `20038a7`.** Twelve declared boots end as declared; a program at CPL 3 gets `#UD` and zero answers. The restore stage failed once and passed in its declared repeat. The boots show the new handlers for `RSM` and `CPUID` only; in the nested guest `RDPRU`, `MONITORX` and `MWAITX` raise `#UD` without an exit for the instruction.

**[277 · The cohort for the per-vCPU state split](trials/277.md) — draft #465 at `59d316d`.** All ten pairs completed. No row is classified, which is unresolved and not equivalence. Host tests and an image build on the same computer overlapped the start of the timing pass of pair 1, before the benchmark ran; no row is classified with or without that boot.

**[278 · One pair with two new benchmark rows](trials/278.md) — draft #473 at `74ddbc9`.** Counts only, host not quiet: `mem_random_chase` and `timer_wait_500us` measure without errors; 19 of 24 earlier rows are inside the range of six pairs on `main`. The `timer_wait_500us` ratio is not usable: its control waited about 15 ms.

**[276 · Boots of the complete per-vCPU state split](trials/276.md) — draft #465 at `52d86ae`.** Fifteen declared boots end as declared: the fixture images agree with `main`, the injected disk loss stops by name and five Windows boots reach the receipt. Whether an exit takes longer is left to a cohort.

**[275 · One `debug` boot after the review fixes](trials/275.md) — draft #469 at `a222775`.** `release`, `bench` and `disk-lost` came out byte-identical to the images already booted; the changed `debug` image reached the receipt with no stop line. The stop for a lost probe read is shown by the host test only.

**[274 · One pair with the disk-completion change](trials/274.md) — draft #469 at `b2dc98e`.** Counts only, host not quiet: 18 of 24 rows inside the spread of six pairs on `main`; `mem_first_touch_4k` is about 7 % above it, cause not established. The two file rows take slightly fewer exits.

**[273 · A lost disk completion ends in a named stop](trials/273.md) — draft #469 at `b2dc98e`.** The negative image stopped with `DISK TIMEOUT` after its 60 s bound; six Windows boots reached the receipt and the guest's disk check passed. Not shown: that a late completion ever happened in a real run.

**[272 · The cohort for the per-vCPU state split](trials/272.md) — draft #465 against `main`.** Ten pairs started, three completed: after a silent hypervisor boot in pair 4 the guest's disk held a damaged user profile. The declared question is not answered and no row is classified; #465 stays unmerged.

**[271 · One pair at the per-vCPU state split](trials/271.md) — draft #465 at `2bc46f6`.** Counts only, host not quiet: 15 of 24 rows inside the spread of the pairs on `main`; three intercepted rows are just above it. One exit per operation is unchanged; whether an exit takes longer is left to a cohort.

**[270 · Boots for the per-vCPU state split](trials/270.md) — draft #465 against `main`.** Fixture images agree with the base and every Windows boot reached the receipt, but one declared rule fails: one of five split boots has an exit count at the receipt 0.7 % above the base range. The change is not cleared by this trial.

**[269 · Forty boots, default and per-processor probe image](trials/269.md) — `main` at `42549e3`.** Twenty boots of each, alternating, rule declared first: all forty reached the receipt and held 60 s with no stop line; four of four processors launched in every probe boot. The timeout of 226 did not recur; one in 30 boots of the probe image overall.

**[268 · Clock checks on a normal pair](trials/268.md) — #457 at `4766994`.** On the images of 262, provenance required. No clock read went back, no clock row saw a fault, all 26 profile windows kept pace with the hypervisor's reference within about 3 ms, the whole run within 0.022 %. The reference is the source of the guest's clocks, so this checks the hypervisor's arithmetic, not an independent clock.

**[267 · Clock-fault image with the program of #457](trials/267.md) — image of `main`, program and tools of #457 at `4766994`.** The faulty clock of 263 and 264 again. The program counted 1,245 backward samples and none of the other kinds, its chain of harness reads stayed clean, the run ended `result=FAIL` and the tool refused the log naming row and kind.

**[266 · Run provenance stated by the driver and checked by the tools](trials/266.md) — #453 at `7d4c1f5`.** One pair on the images of 262. The driver wrote one file naming the three runs, their images, receipts and the restore; both validations and the figure command required it and accepted it. Counts as in 262.

**[265 · Benchmark with clock rows that fail the run, one pair](trials/265.md) — #455 at `aa8b030`.** The corrected program on the normal images of 262: all clock rows clean, both runs `result=PASS`, both passes validated, exits per operation as in 262. The host was not quiet, so the times are not claimed.

**[264 · Clock-fault image with the corrected benchmark program](trials/264.md) — image of #458 at `af3a98b`, program and tools of #455 at `eb48d00`.** The same faulty clock as in 263. The program counted 1,250 backward samples, ended `result=FAIL`, and the tool refused the log naming `rdtsc_lfence`. The control run on the same program passed.

**[263 · Clock-fault image with the benchmark program of `main`](trials/263.md) — image of #458 at `d145049`.** The image hands the guest a backward time-stamp counter value inside a tight loop. The program of `main` counted 1,253 backward samples in `rdtsc_lfence`, ended `result=PASS`, and the tool of `main` printed `VALID`. The parser of #455 refuses the same log by name.

**[262 · Display copy at 60 Hz, repeated with the usual collection procedure](trials/262.md) — `main` after #441, at `1caaf9c`.** Same images as 261. The row times repeated (`rdtsc_lfence` 2,710 against 2,718 ns per op) and the profile boot was normal: 3.92 million exits before the benchmark, 5.27 million at its end. The abnormal boot of 261 did not return; the firmware change is not shown to cause it.

**[261 · Guest frame copied to the outer display at 60 Hz](trials/261.md) — #441 at `b2bedb9`.** One pair against the five boots of the parent in 249: rows made of exits took about 40 % less time, rows without exits did not move, the row's own exits per operation unchanged. The profile boot started the benchmark late with three times the usual exits; its whole-run totals are not comparable and the cause is not established.

**[259 · LFENCE; RDTSC comparison, ten pairs per build](trials/259.md) — #424 and #430.** `rdtsc_lfence` under the hypervisor took 5,028 ns per op on the original build and 4,611 on the patched, lower in all ten adjacent pairs. By the rule fixed before the second half the patched build is faster; the rows that should not move are unresolved. Every pair is kept.

**[258 · LFENCE; RDTSC, original build 10/10](trials/258.md) — #424 at `d283849`.** Both measured passes validated, 24 of 38 ratios were available and the original logon script was restored.

**[257 · LFENCE; RDTSC, patched build 9/10](trials/257.md) — #430 at `07d7dcf`.** Both measured passes validated, 24 of 38 ratios were available and the original logon script was restored.

**[256 · LFENCE; RDTSC, original build 9/10](trials/256.md) — #424 at `d283849`.** Both measured passes validated, 24 of 38 ratios were available and the original logon script was restored.

**[255 · LFENCE; RDTSC, patched build 8/10](trials/255.md) — #430 at `07d7dcf`.** Both measured passes validated, 24 of 38 ratios were available and the original logon script was restored.

**[254 · LFENCE; RDTSC, original build 8/10](trials/254.md) — #424 at `d283849`.** Both measured passes validated, 24 of 38 ratios were available and the original logon script was restored.

**[253 · LFENCE; RDTSC, patched build 7/10](trials/253.md) — #430 at `07d7dcf`.** Both measured passes validated, 24 of 38 ratios were available and the original logon script was restored.

**[252 · LFENCE; RDTSC, original build 7/10](trials/252.md) — #424 at `d283849`.** Both measured passes validated, 24 of 38 ratios were available and the original logon script was restored.

**[251 · LFENCE; RDTSC, patched build 6/10](trials/251.md) — #430 at `07d7dcf`.** Both measured passes validated, 24 of 38 ratios were available and the original logon script was restored.

**[250 · LFENCE; RDTSC, original build 6/10](trials/250.md) — #424 at `d283849`.** Both measured passes validated, 24 of 38 ratios were available and the original logon script was restored.

**[249 · LFENCE; RDTSC comparison, five pairs per build](trials/249.md) — #424 and #430.** The patched timing was lower in all five blocks. The ten repetitions per build were completed in [259](trials/259.md). Both sets of on/off figures and the individual results are linked in the trial.

**[248 · LFENCE; RDTSC, original build 5/10](trials/248.md) — #424 at `d283849`.** Both measured passes validated, 24 of 38 ratios were available and the original logon script was restored.

**[247 · LFENCE; RDTSC, patched build 4/10](trials/247.md) — #430 at `07d7dcf`.** Both measured passes validated, 24 of 38 ratios were available and the original logon script was restored.

**[246 · LFENCE; RDTSC, original build 4/10](trials/246.md) — #424 at `d283849`.** Both measured passes validated, 24 of 38 ratios were available and the original logon script was restored.

**[245 · LFENCE; RDTSC, patched build 3/10](trials/245.md) — #430 at `07d7dcf`.** Both measured passes validated, 24 of 38 ratios were available and the original logon script was restored.

**[244 · LFENCE; RDTSC, original build 3/10](trials/244.md) — #424 at `d283849`.** Both measured passes validated, 24 of 38 ratios were available and the original logon script was restored.

**[243 · LFENCE; RDTSC, patched build 2/10](trials/243.md) — #430 at `07d7dcf`.** Both measured passes validated, 24 of 38 ratios were available and the original logon script was restored.

**[242 · LFENCE; RDTSC, original build 2/10](trials/242.md) — #424 at `d283849`.** Both measured passes validated, 24 of 38 ratios were available and the original logon script was restored.

**[241 · LFENCE; RDTSC, patched build 1/10](trials/241.md) — #430 at `07d7dcf`.** Both measured passes validated, 24 of 38 ratios were available and the original logon script was restored.

**[240 · LFENCE; RDTSC, original build 1/10](trials/240.md) — #424 at `d283849`.** Both measured passes validated, 24 of 38 ratios were available and the original logon script was restored.

**[239 · Quiet timing and profiling builds](trials/239.md) — VMware bench, #425 at `5154ffc`.** The timing run produced 11 serial lines instead of 4,367 in 238. Both passes validated. The event fixture gave the same 20 guest checks with tracing on and off, and the negative still stopped by name. The system-call window contained more exits, not fewer.

**[238 · Virtual TPR and guest page faults together](trials/238.md) — VMware bench, draft #419 at `f2d695b` with #415, #416 and #420.** The Windows profile had 4,551,832 exits to C against 7,552,417 in 231, no CR8 or guest `#PF` row and zero stub exits. The system-call window still contained 544 other exits across 3,670,016 calls. The event and interrupt-shadow fixtures passed; the negative image stopped at `MSR WRITE REFUSED`. One boot per arm on a busy host supports counts only.

**[237 · Reproducible images: an image hash now names source and toolchain, and the booted images are the ones built at the tip](trials/237.md) — VMware bench, seven runs of draft #420 in two sets.** Two builds of one source now give the same bytes, within one toolchain version: `cl` 19.50.35729 and 19.51.36246 give two stable, different sets of hashes, and the bench adopts 19.50.35729. The four images booted hash to the same values as the images built at the tip `3b75ed5`. Both fixtures passed, the negative image stopped as designed, and Windows reached the receipt with images of both toolchain versions. No firmware source changes, no ledger row.

**[236 · The interrupt shadow survives a lazy restart: second bench round of the fix for the stop of 232](trials/236.md) — VMware bench, seven runs of draft #416 in two rounds.** A new fixture case makes an interrupt pending before `STI` and restarts the next instruction after a nested page fault: the interrupt waited for that instruction, and the handler ran once. The image without the fix stopped again, now with `EI=0`: no event delivery was in progress. The existing event fixture ran unchanged, and a Windows boot of the tree that will merge (`a88853b`) reached the receipt with 5,850,927 exits, without taking the new path. A correctness record: no intercept changes, no ledger row.

**[235 · CR8 left to the processor's virtual TPR: measured against 231](trials/235.md) — VMware bench, a fixture pair, one Windows boot and one `hvbench` pair of draft #419.** No CR8 exit is left: 231 had 60,340,017 in the entry stub and 538,280 reaching C. Exits that reached C fell from 7,552,417 to 5,345,082, and a system call takes no exit where it took four. On this nested bench the system call went from 5,166 ns to 82 ns and the run reached the end of the benchmark at 56.5 s of the reference clock instead of 164.7 s. The fixture held a masked interrupt and delivered it once when CR8 dropped. Open: the board's clock is sampled only at exits, which are now sparser. The host was not quiet.

**[234 · The stop of 232 reproduced in a fixture and fixed: lazy admission inside an interrupt shadow](trials/234.md) — VMware bench, four runs of draft #416.** A test guest built without the fix stopped on the fault of 232: an instruction fetch from a page not yet admitted, with the interrupt shadow set, same EXITINFO1, `LZ=1`. With the fix (`74cd15e`) the same fetch and two more faults inside a shadow were restarted, each with an `HV:NPT:INTSHADOW` line. The existing event fixture ran unchanged. A Windows boot reached the receipt without taking the new path. The fix is in review; an emulated device access inside a shadow is still a stop.

**[233 · Guest #PF, #BP and #OF no longer intercepted: measured against 231](trials/233.md) — VMware bench, a fixture pair, one Windows boot and one `hvbench` pair of draft #415.** The intercepted-`#PF` row, 790,680 exits in 231, is absent, and exits that reached C fell from 7,552,417 to 6,581,230 (−12.9 %). Three Windows boots read 5.87 to 6.14 million exits at the logon receipt, where six earlier boots read 6.90 to 8.21 million. (Note added 2026-12-18, record [237](trials/237.md): a later boot without the intercept read 7,350,694 in a 331 s boot; the receipt count moves with boot length, and the comparison that stands is the end-of-run table.) The fixture delivered a guest `#PF`, a `#PF` whose delivery was interrupted, and a `#PF` inside an `INT3` delivery once each. The hypervisor's time did not fall: the MSR row cost eight times as much at the same count, on a host that was not quiet.

**[232 · Repeat of the baseline pair: timing repeated, profile pass stopped on a refused nested page fault](trials/232.md) — VMware bench, same binaries as 231.** The control repeated within 4 %. Of the hypervisor rows, the system call, `cpuid_leaf1` and `qpc_read` repeated within 4 %; `mem_first_touch_4k` and `rdtsc_lfence` came out at 0.55 and 0.69 of 231. The profile-on image stopped before logon on an instruction fetch the board refused, taken with the interrupt shadow set; 32 earlier Windows boots with run records had not shown it. No exit counts and no figures for this pair. The cause is not established.

**[231 · First hvbench pair: where the exits come from (baseline)](trials/231.md) — VMware bench, one control boot and two passes.** At `ce352ad`, 7,552,417 exits reached C from first guest entry to the end of the benchmark and another 60,340,017 CR8 exits were retired in the entry stub, 88.9 % of all exits. Per operation: one CPUID exit per CPUID, one RDTSC exit per RDTSC, one port-I/O exit per `QueryPerformanceCounter` call, four CR8 exits per system call. Intercepted guest page faults are the largest host-time row. The times are nested-bench times, not bare metal, and the two hypervisor boots differ by up to 2.98 times.

**[230 · The interrupted INT1 is delivered once: the event fixture with the re-execute rule and a single-step case](trials/230.md) — VMware bench, three runs.** With a rule that lets an interrupted `INT1` execute again when it had not retired (`cd6062c`), the fixture's interrupted `INT1` ran its handler once, where 229 counted two. A single-step trap exited as an intercepted `#DB` and was delivered once with DR6.BS set. A Windows boot of the branch reached the receipt with a matching guest record and none of the three markers. The path for a RIP saved after the `INT1` is host-tested only.

**[229 · Event fixture: interrupted deliveries re-injected on real exits, an ICEBP stop and its fix, and an interrupted INT1 that is delivered twice](trials/229.md) — VMware bench, seven runs.** An opt-in test guest made the board complete four interrupted event deliveries (EXITINTINFO types 4, 3 and 0) and accept a same-value APIC_BASE write. A Windows boot stopped on an ICEBP intercept that `main` requests with no handler; with the intercept dropped (`75445ed`), a plain `INT1` was delivered once without an exit and two Windows boots passed with guest records. Not fixed: an `INT1` whose delivery is interrupted runs its handler twice.

**[228 · A paired series of the default and the multi-processor image, each run held past the receipt, with a guest record for every run](trials/228.md) — VMware bench, nine runs.** One boot of the image of `main` and four alternating pairs of the default and `HV_STOCK_SMP=1` images of `aebd101` each reached the wire receipt, stayed up 60 s more with no stop line, and left a guest-written record with the same exit count as the serial line. The opt-in image has now run ten times: nine reached the receipt, the first timed out, cause not established. The series does not show a difference between the two images and cannot rule out a rare event on either.

**[227 · The multi-processor branch on main's tree: default image, opt-in self-test, and a guest-side receipt](trials/227.md) — VMware bench, three runs.** `feature/vmw-smp` merged with `main`'s tree (`aebd101`): the default image and the `HV_STOCK_SMP=1` image each reached the wire receipt with no stop line, and four processors launched in the opt-in image. A third run was left idle about 210 s past the receipt, and the guest's own log for it matches the serial line. Across 226 and 227 the opt-in image ran six times: five reached the receipt, the first timed out, cause not established.

**[226 · An APIC_BASE rewrite stop and its fix, interrupt events and the exit profile on main's tree, the first multi-processor self-test, and a guest-side receipt](trials/226.md) — VMware bench, ten runs.** A default image stopped on a guest WRMSR to APIC_BASE; images with the fix (`155955b`), with interrupt events and with the exit profile each reached the wire receipt with no stop line. With `HV_STOCK_SMP=1` all four processors launched a one-instruction guest; the Windows boot behind it timed out on the first run and passed on three repeats of the same image, cause not established. One run was left idle about 240 s past the receipt, and the guest's own log for it matches the serial line. No earlier runner boot left a guest-side record, and no profile was read.

**[225 · Host controls for the loader reservation, boot recovery policy, runtime handoff and diagnostic-wire scope](trials/225.md) — host only.** Four host tests on two draft branches (`12e7467`, `fad1413`) exited 0 on synthetic inputs. No firmware profile includes the recovery or handoff header. No loader was started, nothing booted and no guest ran.

**[224 · Four topic images booted on the VMware bench, one run each](trials/224.md) — VMware bench, topic branches not in `main`.** Images for exit dispatch (`97008bb`), interrupt events (`8eb27b2`) and NPT policy (`be7e566`) each reached the three-request CPL 3 wire receipt with no stop line. The nested SVM fixture (`64757ba`) ran to `NESTED:FIXTURE:PASS` in 15 serial lines. No repeat, no guest-log readback, and no evidence of which new paths the guest exercised.

**[223 · Windows 10 reached a logged-on desktop under VMware nested SVM, one vCPU](trials/223.md) — VMware bench, not the Hyper-V campaign.** Six development boots and one boot of committed source (`e164214`) ended with three accepted CPL 3 diagnostic-wire requests and no stop line. The committed-source boot before it stopped on an unhandled POPF intercept. One passing boot of committed source, no guest-log readback for it; W04 and W05 are not declared passed.

**[222 · A host model of AMD-Vi tables, page tables and start order](trials/222.md) — host only.** At `a961ff2` the four host tests exited 0 against synthetic IVRS tables and a fake register file. Four review findings were open at that revision. No IOMMU was programmed, no real IVRS table was read and no isolation is claimed.

**[176 · Bench A was Saved, not Running](trials/176.md).** The runner stopped before creating a checkpoint. The saved display matched 175, but the diagnostic did not boot.

**[221 · Two cold VARS stores and stock CMOS memory discovery](trials/221.md) — host only.** A write to one VARS copy left the template and the next cold copy unchanged. The pinned OVMF sizing code computed 2 GiB from CMOS but only 640 KiB from the split E820 input. No guest boot.

**[175 · GetMemoryMap returned 14 descriptors to Boot Manager](trials/175.md).** Windows used the first descriptor’s Type (`4`, `EfiBootServicesData`) and copied 12 descriptor prefixes. The monitor stopped before a Windows call; a complete map walk was not observed.

**[174 · Boot Manager freed two pages and reused one for GetMemoryMap](trials/174.md).** `FreePages` released both pages. Windows then obtained one page at the original base and passed its 4096 bytes to `GetMemoryMap`. The monitor stopped inside DXE before the service returned.

**[173 · Boot Manager received two pages of guest loader data](trials/173.md).** Windows called `AllocatePages` through Boot Services offset `0x28`. DXE returned success, and Windows read the allocated base `0x07de0000`. A later indirect call reached a different DXE entry whose source slot remained unknown.

**[172 · Boot Manager used the GetMemoryMap sizing result](trials/172.md).** With a null buffer and zero input bytes, DXE returned `EFI_BUFFER_TOO_SMALL`. Windows tested the status and read the required size, 576 bytes. No map was returned; the next indirect DXE call reached an entry whose service slot was not identified.

**[171 · Boot Manager read a CPUID reply and called GetMemoryMap](trials/171.md).** Both Windows CPUID helpers returned. The first caller read a result dword; the second caller was seen stepping, not necessarily reading its result. The trace stopped at the EFI service entry, before a memory map or status was observed.

**[170 · Boot Manager set guest IF and consumed the STI shadow](trials/170.md).** Two single-step exits showed the shadow set before `RET` and clear at its caller, with IF still set. Windows continued to `CPUID` leaf 0, subleaf 0, but did not execute it. No IRQ delivery was tested.

**[169 · Boot Manager returned from its segment-restore routine](trials/169.md).** The far-return landing passed the saved-state checks. Windows restored all five data selectors and returned to `0x07ef0c5a`. Later the caller reached `STI`; that instruction did not execute.

**[168 · Only the CS granularity bit differed](trials/168.md).** At the same post-return RIP as 167, all audited fields were readable. The GDT and saved CS attributes differed in `G` (`0x800`), not `P`. The saved-state check still failed.

**[167 · Boot Manager’s far return reached the requested RIP](trials/167.md).** A fresh single-step exit reported `RIP = 0x07f2e05e` after `RETFQ`. The full saved-state check failed without identifying the field; no data-selector restoration or near return was observed.

**[166 · Boot Manager loaded both guest descriptor tables](trials/166.md).** The read-only firmware GDT and private-RAM IDT matched the guest context after re-entry. A null-selector `LLDT` retired. The later far-return frame was observed, but the return did not execute.

**[165 · Boot Manager’s firmware GDT request was rejected](trials/165.md).** `LGDT` caused a GDTR-write intercept. The operand described 64 bytes starting at `0xfffffeb0`, outside the validator’s guest-private RAM range. The guest GDTR was not loaded.

**[164 · Boot Manager reloaded its existing CR3 and returned](trials/164.md).** The accepted write used the current guest page-table root, `0x00800000`. Windows retired the next instruction and returned to its caller. Its later `LGDT` was decoded but not executed.

**[163 · Boot Manager’s paging query returned to its caller](trials/163.md).** After reading guest CR0, EFER and CR4, Windows returned `AL = 0`: five-level paging was inactive. The next CR3 write was decoded but not executed; the trace does not show a new page-table root.

**[162 · Boot Manager resumed after reading its virtual time-stamp counter](trials/162.md).** The answer to MSR `0x10` was `0x1400` guest ticks. The instruction following `RDMSR` retired. A later CR0 read was decoded but not executed.

**[161 · Boot Manager entered boot-library initialization](trials/161.md).** The phase-zero firmware call returned zero. After one modeled guest-clock read, Windows requested the time-stamp counter MSR (`0x10`). The intercept stopped the read before a value was supplied.

**[160 · Windows built an application entry with an empty filename](trials/160.md).** Both path conversions returned zero. The builder returned to Boot Manager at RVA `0x313b5`; no file open or disk request was observed.

**[159 · AllocatePages returned EFI_NOT_FOUND](trials/159.md).** The requested address remained `0x102000`; no page was granted. Back in Windows, a register comparison left carry clear and the conditional branch fell through to RVA `0x31333`. It did not test the EFI status.

**[158 · Windows called EFI AllocatePages](trials/158.md).** Boot Manager requested one page at `0x102000`. The call reached the allocator entry; the allocator had not executed.

**[157 · Windows received the registered source device path](trials/157.md).** The second `HandleProtocol` wrote the matching path interface into Windows’ output slot and returned `EFI_SUCCESS` to RVA `0x3128a` with RSP restored. The trace stopped before the instruction there.

**[156 · Windows read a nonzero source-device handle](trials/156.md).** The repaired image changed `DeviceHandle` from null to `0x07fa8698`. The terminal stopped at `DEVICE`: the next field’s label exceeded the renderer’s width. The second protocol outcome is unknown.

**[155 · Windows obtained an error from the source-device lookup](trials/155.md).** Windows passed a null source handle to its second `HandleProtocol` call and received `EFI_INVALID_PARAMETER` at RVA `0x3128a`. This isolates the EFI source-device handoff; it does not demonstrate a disk read or kernel entry.

**[154 · Windows Boot Manager took the zero-status fallthrough](trials/154.md#result--windows-retired-the-branch--2144-utc).** In one cold boot on A, Windows retired NOP, TEST and JNZ after `HandleProtocol` returned success. Next RIP was RVA `0x31251`; its instruction did not run. No second protocol lookup, Windows loader, kernel or installed process was observed.

**[153 · Windows Boot Manager received EFI_SUCCESS from HandleProtocol](trials/153.md).** One cold boot on A: the guest returned to the pushed Windows PC with the original stack pointer. No subsequent caller instruction, Windows kernel or installed process was observed.

**[152 · Windows caller branch: host controls passed, no VM boot](trials/152.md).** A separate candidate distinguishes zero from nonzero EFI status after a verified return. The frozen 151 runner cannot dispatch as packaged ([#286](https://github.com/kuro1337WStuff/hv/issues/286)).

**[151 · W04 grant request withdrawn, no boot](trials/151.md).** The frozen runner misread an idle writer lock as STOP. A separately qualified runner retains all genuine vetoes; the 151 release cannot be transferred.

**[150 · W04 window expired without an observed boot](trials/150.md).** After the 12:15 UTC cutoff, A was Off on its 21-checkpoint baseline. The protected runner was not installed and no run evidence was found.

**[149 · Checkpoint created; guest not booted](trials/149.md#checkpoint-created-before-mount).** The old listener retired and one A submission ran. The VM parent changed before the new checkpoint appeared in enumeration. A later locked read confirmed the exact 21st child; 149 is spent.

**[148 · Checkpoint created; Windows guest not booted](trials/148.md#checkpoint-readback).** The A listener handoff succeeded. The receiver stopped before mount: it saw the old 19-checkpoint inventory immediately after the call returned. A later locked read confirmed the returned Off child as the twentieth checkpoint. The trial is spent.

**[147 · Bench A checkpoint created; guest not booted](trials/147.md#checkpoint-reconciliation).** The authorized sender submitted once. The receiver stopped during checkpoint verification before mounting the frozen image. A is Off with 19 checkpoints; the reservation is spent.

**[146 · Boot Manager called the HandleProtocol entry](trials/146.md).** After 23 post-entry instructions A stopped before executing the firmware routine. A follow-up matched the register call and the exact DXE entry using the frozen inputs. Neither a service return nor a Windows kernel start was observed.

**[145 · W04 loader diagnostic frozen; VM not run](trials/145.md).** The checkpoint inventory guard stopped A before power-off. Read-only inspection verified the saved 144 screen and its ancestry. No Windows progress claimed.

**[144 · First Windows Boot Manager instruction retired](trials/144.md): W03 PASS on bench A.** One cold boot of the frozen 143 image advanced RIP by four bytes and reduced RSP by 40. The queue retained `ATTENTION` for the unapproved screen. Windows kernel start remains unverified.

**[143 · Windows entry prefix corrected; VM not run](trials/143.md):** the host rejected 1,020 altered entry encodings. Read-only follow-up established that the saved checkpoint displayed the exact 142 STOP with darker text. No boot occurred in trial 143.

**[142 · DXE write fault repaired](trials/142.md):** bench A reached load-ready and transferred to the signed Windows Boot Manager entry. The entry verifier rejected the REX prefix before executing the first instruction. W03 remains open; screenshot and exact next check in the trial.

**[141 · Windows Boot Manager handoff](trials/141.md):** bench A reached DXE, then faulted writing its own sealed `.text`. The Windows load-ready marker and retired entry count were both zero. W03 remains open.

**[140 · Guest PEI memory to DXE Core](trials/140.md):** in one cold bench A run, PEI reported verified guest-private page `0x07ff5000`, then DXE Core issued its marker at `0x07fd8365`. W02 passed on review; queue `ATTENTION` retained. Next: guest UEFI executes Windows Boot Manager.

**[139 · L2 reset to OVMF SEC](trials/139.md):** on bench A, the cold reset fetch at `0xfffffff0` and the first fetch at the pinned SEC entry `0xfffd44d4` appeared in one run. W01 passed on review; the queue retained `ATTENTION` for the unpinned screen. Next: PEI to DXE, not Windows yet.

**[138 · Bench A PIC recovery](trials/138.md):** one boot of the frozen 086 image showed the valid PIC initialization and the matched refusal, including all four missing refusal fields. The queue stopped at `ATTENTION` because the screen was unpinned. No Windows boot or firmware promotion.

**[137 · Drive identity versus disc readiness](trials/137.md):** the same host target returned its 36-byte identity with and without media. Only the ready medium returned capacity and a known sector. An absent target returned neither identity nor data. No ISO or VM.

**[136 · Optical capacity and last readable sector](trials/136.md):** the final sector on an authored medium was readable; a straddle and the first out-of-range address were refused without a backing read. The candidate ISO's recorded size was checked without opening it.

**[135 · Two-sector optical READ(10)](trials/135.md):** the host command returned all 4,096 expected bytes and matched [134](trials/134.md) across the sector boundary. Invalid requests left the output unchanged without a backing read. No AHCI controller or guest ran.

**[134 · Windows installation bytes on optical media](trials/134.md):** the named outer file and raw sectors agreed on a 64-byte boundary-crossing range; a one-sector shift and a shortened view both failed. [Reusable host witness](reports/install-content-134.witness.json). No guest read.

**[133 · Reproducible journal figures](trials/133.md):** [Functional outcomes by build](reports/functional-outcomes.svg) · [matched benchmark ledger](reports/benchmark-ledger.svg) · [input manifest](reports/analytics.json). No eligible elapsed-time cohorts yet.

**[132 · Windows Setup optical child](trials/132.md):** in the selected Setup index the optical model resolves to `cdrom.sys`; an otherwise identical disk does not match the named optical INF. [Source rows](reports/optical-child-132.json). No driver ran.

**[131 · Windows optical storage decision](trials/131.md):** target a Q35 virtual chipset with AHCI and one read-only ATAPI drive for nested rehearsal. Setup has a candidate controller driver, not a demonstrated optical driver binding or readable disc. [130–131 figure](reports/windows-rehearsal-131.svg) · [source](reports/windows-rehearsal-131.json).

**[130 · Firmware reset address](trials/130.md):** one read at `0xfffffff0` returned the final 16 bytes of an inert CODE buffer. Removing its last page produced no backing reads and no output change. No firmware instructions ran.

**[129 · Loaded kernel identity](trials/129.md):** the post-load check matched the full authenticated payload and caught a changed last byte. It does not establish that the pages stay unchanged. [128–129 figure](reports/linux-admission-129.svg) · [source](reports/linux-admission-129.json).

**[128 · Cold syscall state](trials/128.md):** the stored entry image passed clean and failed with each of eight stale fields. Host test only; effective CPU-state transfer is still open.

**[127 · Windows Setup storage-driver inventory](trials/127.md):** boot image 2 contains an AMD64 AHCI driver. That does not establish a driver for the proposed virtio-SCSI controller, or prove that Setup can read a virtual CD. [126–127 figure](reports/cache-and-storage-127.svg) · [source](reports/cache-and-storage-127.json).

**[126 · Windows L3 sharing](trials/126.md):** the 9950X had two OS-visible 32 MiB unified L3 caches, each shared by eight complete SMT cores. The observed masks cover all 32 logical processors exactly once. No 9950X3D was measured.

**[125 · Guest UEFI memory-map key](trials/125.md):** allocating one page invalidated the previous key. The stale exit failed, the fresh exit succeeded, and boot-only operations became unavailable. [124–125 figure](reports/windows-prerequisites-125.svg) · [source](reports/windows-prerequisites-125.json).

**[124 · Windows-visible cores and SMT siblings](trials/124.md):** the 9950X development host reported 16 two-thread cores; an independent Windows call counted the same 32 active logical processors. This does not qualify the 9950X3D or show that the hypervisor started any of those processors.

**[123 · Overlapping ELF segment copies](trials/123.md):** the two file-backed destinations matched their immutable sources. Copying memory size instead of file size damaged the tail even though the entry-page digest still matched. [122–123 figure](reports/serial-and-segments-123.svg) · [source](reports/serial-and-segments-123.json).

**[122 · Bounded UART capture](trials/122.md):** one shared UART recorded 20 binary bytes, preserved IRQ4 service at capacity, and rejected new bytes after S5. The original 16-byte fixture stayed fixed.

**[121 · Relocated BSS boundaries](trials/121.md):** the pinned clear covers 103,656 bytes. Rounding its start down erased file-backed data; rounding its end up erased a suffix guard.

**[120 · One clock for both PIT channels](trials/120.md):** at 8,401 virtual ns, bulk and partitioned advances both produced 10 pulses and the same IRQ0 regrant. Only the running S5 control advanced beyond that point. [120–121 figure](reports/shared-clock-and-loader-121.svg) · [source data](reports/shared-clock-and-loader-121.json).

**[119 · Virtual S5 with pending interrupts](trials/119.md):** a busy timer, serial port and interrupt-controller pair stopped at tick 8. Its running twin granted four interrupts. [118–119 figure](reports/cold-state-and-shutdown-119.svg) · [source data](reports/cold-state-and-shutdown-119.json).

**[118 · Cold legacy FP state](trials/118.md):** two different prior fills produced the same initialized 512 bytes without modifying the neighboring GPR bank. The existing CPU-floor EFI rebuilt with its reviewed `.text` digest.

**[117 · Final Linux boot-input copies](trials/117.md):** the host layout contained the exact pinned command line and initramfs. Corruption after the copy failed independently of staging authentication.

**[116 · Shared timer, SCI and serial priority](trials/116.md):** the modeled PIC pair accepted `30h`, `39h`, `34h`. A master-first EOI freed the UART without releasing SCI at the slave. [Paired report](reports/linux-platform-117.svg) · [source data](reports/linux-platform-117.json).

**[115 · Timer and serial interrupt priority](trials/115.md):** one master PIC retained both masked requests and accepted IRQ0 before IRQ4. MSVC and hosted GCC matched across all 27 trace lines. [Paired report](reports/device-integration-115.svg) · [source data](reports/device-integration-115.json).

**[114 · Hosted checks for feature PRs](trials/114.md):** Ubuntu reproduced the Windows COM classification and quick PIT results, including the frozen-clock controls. No guest boot.

**[113 · Fast PIT calibration](trials/113.md):** the pinned algorithm recovered 610,909 kHz from a prescribed virtual clock at iteration 33. A missed final verification returned zero even with the same candidate frequency. [Paired host results](reports/linux-devices-113.svg) · [source records](reports/linux-devices-113.json).

**[112 · Linux COM1 type identification](trials/112.md):** both scratch patterns read back on the modeled 16450. Each read-only scratch control matched only one pattern and was classified as an 8250, not an absent port. Host-only; no tty or IRQ delivery.

**[111 · OVMF needs a guest platform, not just an ISO](trials/111.md):** the current L2 does not provide the high reset fetch required by the reviewed firmware, and its synthetic optical reader is not a storage controller. Windows is deferred; no firmware or installer ran. [Readiness figure](reports/entry-readiness-111.svg) · [source records](reports/entry-readiness-111.json).

**[110 · Potential writes to the linked Linux entry page](trials/110.md):** five alternative-instruction records name three distinct sites covering 18 bytes. An on-disk page hash is not proof that the page remains immutable. Linux stayed non-executable; no guest ran.

**[109 · BusyBox's declared library](trials/109.md):** the pinned archive supplies BusyBox's sole named dependency via a relative link to musl. The loader's own SONAME matches; it names no further libraries. Metadata only, not a PID 1 receipt. [Paired host results](reports/boot-media-109.svg) · [source records](reports/boot-media-109.json).

**[108 · EFI optical file selection](trials/108.md):** the host reader found seven marked bytes in the EFI image, bypassing the BIOS decoy. A one-byte platform change stopped all image reads. This was synthetic media, not a Windows boot.

**[107 · Windows optical boot path](trials/107.md):** the catalog selects a different EFI application than the same-named file in the outer filesystem. The EFI BCD points to Windows Setup. L2 has no demonstrated optical boot service; no installer ran. [Readiness figure](reports/guest-readiness-107.svg) · [source records](reports/guest-readiness-107.json).

**[106 · Two independent cold-boot records](trials/106.md):** the host comparator rejected reused starts, resumes and overlapping terminal captures. Matching output from separate synthetic boots was accepted without changing either disposition. No qualifying Linux boots yet.

**[105 · No device I/O after virtual S5](trials/105.md):** serial and ACPI traffic shared one running-state check. The capture stayed `AB` after shutdown; subsequent I/O left device state and operands untouched. [Paired host results](reports/fixed-platform-105.svg) · [source records](reports/fixed-platform-105.json).

**[104 · Published ACPI register contract](trials/104.md):** the guest-RAM validator refused wrong SCI, PM1 and `_S5_` fields even after checksums were repaired. The writable FACS lock remained valid. Host test only.

**[103 · Pinned initramfs interpreter chain](trials/103.md):** `/init` names `/bin/sh`, which resolves to BusyBox and its musl interpreter. The [boot-input figure](reports/boot-inputs-103.svg) and [source records](reports/boot-inputs-103.json) cover two offline checks, not a guest boot.

**[102 · Linked kernel entry page](trials/102.md):** two independent file-offset calculations agreed on all 4,096 bytes. The page belongs to `.init.text` inside a writable, non-executable load segment. Linux stayed NX.

**[101 · Feature-phase journal report](trials/101.md):** [rendered figure](reports/feature-phase.svg) and [source records](reports/feature-phase.json). Host and nested outcomes stay separate, including failure, hold and not-run. No performance baseline yet.

**[100 · Byte access to the PM1a event block](trials/100.md):** byte writes independently cleared global or wake status. Deasserting IRQ9 did not acknowledge either interrupt controller or shut down a guest.

**[099 · Legacy serial existence probe](trials/099.md):** COM1 returned `0/f` across the two IER reads. COM2–4 returned `f/f` and never touched COM1. This was a host replay, not guest serial discovery.

**[098 · ACPI event through the PIC cascade](trials/098.md):** enabled GBL status produced IRQ9. The virtual controllers accepted vector `0x39`; both specific EOIs were needed before another acceptance. No CPU handler ran.

**[097 · Linux fallback PIT calibration replay](trials/097.md):** both synthetic intervals returned 2,500,000 virtual kHz using the last low sample. Too few samples and excessive gaps were rejected; a frozen clock exhausted the test budget without returning a calibration result.

**[096 · IRQ9 trigger configuration](trials/096.md):** the emitted FADT selected IRQ9. Programming the edge/level registers did not unmask IRQ9 or assert an ACPI event.

**[095 · Virtual cycles and shared PIT time](trials/095.md):** a sampled channel-2 interval matched the independent calculation, including rounding. No host frequency was measured.

**[094 · Bench B remains held](trials/094.md):** the prior batch ended, but a read-only check found an incompatible handle on the session lock. No worker was changed and no VM ran.

Earlier platform trials: [093 · shared PIT pulses](trials/093.md), [092 · ACPI event registers](trials/092.md), [091 · PIT one-shot and disable](trials/091.md).

Earlier host controls: [090 · independent virtual shutdown](trials/090.md), [089 · periodic IRQ0 service](trials/089.md), [088 · pinned init serial markers](trials/088.md), [087 · PIT periodic reload](trials/087.md). None established a Linux boot.

Latest host-only trials: [086 · corrected PIC formatter and retained image](trials/086.md), [085 · PIC profile and formatter controls](trials/085.md), [084 · IRQ0 build comparison](trials/084.md), [083 · fixed-read guide and media readback](trials/083.md), [082 · PIC setup and IRQ0](trials/082.md), [081 · session startup success and refusal](trials/081.md), [080 · PIT integration and profile builds](trials/080.md), [079 · worker identity; B refused](trials/079.md), [078 · frozen UART media](trials/078.md). Earlier: [077 · lane and board controls](trials/077.md), [076 · UART EFI differences](trials/076.md), [073 · UART identity gate](trials/073.md), [074 · lane preflight](trials/074.md), [075 · external holds and STOP](trials/075.md). [072 · PIC formatter diagnosis](trials/072.md) does not change 068.

## 041 · 2026-11-25 · State, bounded exits, and timer wake after firmware handoff

**Passed on the nested 9950X.** After a `VMMCALL`, the resumed guest used its changed rounding state to calculate 1 (SSE) and 12 (x87); L1 independently checked its registers at both exits. Rejecting an unsupported CPUID request took exactly one entry and left RIP on the instruction. In a fresh guest, L1 reinjected `#UD` at the faulting `UD2`, and the guest handler ran once and returned past it.

The last byte of guest data was writable; the first byte beyond it faulted and left L1's guard intact. In the interrupt fixture, three delivered requests produced three acknowledgements, including one after the guest halted and its virtual timer expired. L2 transmitted `L2:UART:TX` one byte at a time, then halted at a different site with a success marker.

![Standalone L1 observations, from FP state and the unsupported exit through the independent UART and timer-wake halt](images/l1-package-041.png)

The [test ledger](test-report.md#041--2026-11-25--standalone-runtime-package-and-two-processor-control) includes the separate two-processor control, the media hashes, and why the queue ended `ATTENTION` even though the firmware passed. This is a fixed guest, not a Linux boot.

## 040 · 2026-11-25 · One guest address reads two different backing frames

**Passed in `HV-SVM-L1`.** The same guest load from GPA `0x2000` returned `0xA11A`, then `0xB22B` after the standalone L1 changed the backing frame and requested a local translation flush. Both entries reached the same halt. L1 independently read the two backing words and found both original markers intact: this was a mapping change, not a rewrite of the data.

![L1 framebuffer showing both guest RAX values, the two matching HLT exits, and both intact backing words](images/l1-npt-remap-040.png)

This was the fifth boot in one supervised batch. Handoff (including COM1), L2 entry, CPUID resume, and write protection passed before the new remap screen stopped the queue for review. The [ledger](test-report.md#040--2026-11-25-local--standalone-backing-frame-remap-and-baseline-batch) records all five image digests.

## 039 · 2026-11-25 · Standalone L1 revokes write access to a live guest mapping

**Passed in `HV-SVM-L1`.** With the mapping writable, the guest stored `0xA5` at GPA `0x2000` and reached `HLT`. L1 reset the byte to `0x5A`, made the same backing page read-only, and requested a local translation flush on re-entry. The identical store then faulted at its first byte (`RIP=0x1000`). L1 read the backing byte directly: `0x5A` before and after.

![Standalone L1 framebuffer showing the writable control, read-only nested page fault, and unchanged backing byte](images/l1-npt-write-039.png)

The [test record](test-report.md#039--2026-11-25-local--standalone-l1-npt-write-protection) gives the raw fault fields and image hash. This checks write revocation on one vCPU, not remote invalidation.

## 038 · 2026-11-25 · L2 consumes a CPUID reply after standalone L1 resumes it

**Passed in `HV-SVM-L1`.** After `ExitBootServices`, L1 intercepted the guest's fixed CPUID request at `0x100C` and used the reported next RIP, `0x100E`, to resume the same vCPU. L2 compared EAX, EBX, ECX and EDX against four distinct constants. Only the matching path could set the `PASS` marker and reach the halt at `0x1037`; seeing a second exit alone was not enough.

![Standalone L1 framebuffer showing the CPUID request, two entries, and the guest's success halt](images/l1-cpuid-038.png)

The [test record](test-report.md#038--2026-11-25-local--standalone-l1-cpuid-resume) includes the command, media hash and both exits. The fixed-length fallback for CPUs without next-RIP reporting was not exercised.

## 037 · 2026-11-25 · The standalone L1 launches its first L2 guest

**Passed in `HV-SVM-L1`.** After leaving UEFI boot services, L1 used its own arena to build the VMCB and nested page tables. It mapped just one read-only guest page at `0x1000`. L2 set AX to `0x4C32` and halted. L1 regained control and read the marker from the VMCB, with the saved RIP pointing at the `HLT` instruction itself.

![Post-handoff L1 framebuffer showing HLT exit 0x78, RIP 0x1003 and RAX 0x4C32](images/l1-l2-037.png)

This was one guest entry and one exit, not a guest resume. The [test record](test-report.md#037--2026-11-25-local--one-l2-entry-from-the-standalone-l1) includes the exact image, run command and memory layout.

## 036 · 2026-11-25 · L1 reports an allocation failure after UEFI handoff

**Passed in `HV-SVM-L1`.** After `ExitBootServices`, L1 switched to its private stack and verified a page from its own arena. It rejected a nine-page request without advancing the allocator: the next one-page allocation returned exactly the second arena page. The worker received all four expected lines on COM1, and the VM framebuffer independently displayed the terminal below.

![L1 HANDOFF PASS with matching handoff, ownership, expected OOM and halt markers](images/l1-handoff-036.png)

The queue stopped for first-time screen review. The [run record](test-report.md#036--2026-11-25-local--standalone-l1-handoff) identifies the tested image and serial bytes. No L2 guest or bare-metal boot was part of this test.

## 034–035 · 2026-11-25 · First direct L1 memory handoff image

**Image built; VM acceptance pending.** The new profile tests whether L1 can allocate memory, reject an oversized request, and report the outcome over COM1 after leaving UEFI boot services. The first build failed to link; the corrected image staged, but Windows canceled the worker elevation before any VM operation. There is no guest screenshot or serial result for these attempts. The [ledger](test-report.md#035--2026-11-25-local--standalone-l1-handoff-staged-not-booted) records the image digest and the exact criteria for the first boot.

## 032–033 · 2026-11-25 · One vCPU switches integer and floating-point state together

**Run 033 passed in `HV-SVM-L1`.** L2 changed its integer registers, XMM registers, x87 stack and rounding controls, then exited through `VMMCALL`. On resume it used the two preserved x87 values, `5` and `6`, to round `5 + 6 + 0.25` up to `12`. A separate SSE conversion rounded `0.25` up to `1` using MXCSR. The host recovered its own values after each exit. Restoring the guest's *initial* state would not have passed.

![Console showing distinct host and guest state at VMMCALL and HLT, and both resumed rounding results](images/vcpu-fpstate-033.png)

Reproduce with `python lab/hv_queue.py run --session --rebuild vcpu-fpstate`. The [ledger](test-report.md#033--2026-11-25-local--integrated-legacy-vcpu-context) records the image, exit addresses, and limits of this fixed guest. Run 032 stopped at assembly and did not change the VM.

## 029–030 · 2026-11-25 · Guest rounding mode survives a VM exit

**Run 030 passed in `HV-SVM-L1`.** L2 rounded `1.5` down to integer `1`, changed its mode to round up, and executed `VMMCALL`. After resume, the same conversion produced `2`. Each conversion set only the precision flag. L1 read its own live MXCSR after each exit and found its original rounding mode and status flags, not the guest's.

![VM console showing both integer results, MXCSR samples for L1 and L2, and the success halt](images/vcpu-mxcsr-030.png)

Reproduce with `python lab/hv_queue.py run --rebuild vcpu-mxcsr`. The [test record](test-report.md#030--2026-11-25-local--mxcsr-rounding-and-status-preservation) includes both exits; run 029 stopped during compilation without changing the VM.

## 028 · 2026-11-25 · Host and guest retain separate XMM registers

**Run 028 passed in `HV-SVM-L1`.** L2 checked both halves of XMM0–XMM15 on entry, wrote a different pattern, and exited through `VMMCALL`. On resume it found its own updated values, not the host's values or its initial pattern. It then wrote a third pattern and reached its success HLT. L1 sampled its live registers after each return: all 32 lanes matched its own pattern for that entry.

![VM console showing the VMMCALL and HLT exits with distinct guest and restored host values for XMM15.high](images/vcpu-xmm-028.png)

Reproduce with `python lab/hv_queue.py run --rebuild vcpu-xmm`. The [test record](test-report.md#028--2026-11-25-local--legacy-xmm-register-preservation) includes the measured lane values and the scope of the result.

## 027 · 2026-11-24 · The guest handles an invalid opcode and returns

**Run 027 passed in `HV-SVM-L1`.** L2 executed `UD2` at `0x100C`. L1 intercepted `#UD` and delivered vector 6 without advancing the guest RIP. The guest handler ran once and found `0x100C` on its exception stack, not the address after the fault. Only the handler moved that saved address past the two-byte `UD2`. After `IRETQ`, L2 checked its restored stack and reached the success halt at `0x104F`.

![VM console showing matching intercepted and stacked fault addresses, a single handler entry, and the final guest halt](images/exception-ud-027.png)

Reproduce with `python lab/hv_queue.py run --rebuild exception-ud`. See the [test record](test-report.md#027--2026-11-24-local--invalid-opcode-delivery-and-return) for the injection fields and image digest.

## 026 · 2026-11-24 · Equal interrupt priority stays pending

**Run 026 passed in `HV-SVM-L1`.** At `V_TPR=4`, a queued priority-4 interrupt remained pending even though guest interrupts were enabled and there was no interrupt shadow. The handler count was zero. L1 lowered `V_TPR` to 3 without queuing another interrupt. The handler ran once and saved return RIP `0x100F`, the first instruction after the checkpoint. The guest returned from the handler, recorded progress and halted.

![VM console showing the equal-priority checkpoint and one interrupt delivered after lowering V_TPR](images/irq-priority-026.png)

Reproduce with `python lab/hv_queue.py run --rebuild irq-priority`. The [ledger](test-report.md#026--2026-11-24-local--virtual-interrupt-priority-threshold) distinguishes the firmware result from the queue's first-screen review stop.

## 023–025 · 2026-11-24 · A pending IRQ waits for the STI shadow

**Run 025 passed in `HV-SVM-L1`.** L1 queued vector `0x41` once. At a guest checkpoint with interrupts disabled, the IRQ was still pending and the handler count was zero. L1 resumed L2 without requeuing it. The instruction after `STI` incremented a phase counter. The interrupt handler saw the increment and recorded `0x1018` as its return address: exactly the next instruction.

![VM console showing the IRQ pending with IF clear, one handler entry after the shadow, and a cleared pending bit](images/irq-shadow-025.png)

After `IRETQ`, the guest reached phase 3 and halted with its PASS marker. Run `python lab/hv_queue.py run --rebuild irq-shadow` to reproduce. The [ledger](test-report.md#025--2026-11-24-local--pending-vector-delivered-after-the-sti-shadow) records the image, registers, and two earlier build errors that did not touch the VM.

## 021–022 · 2026-11-24 · One interrupt wakes a virtual CPU

**Run 022 passed in `HV-SVM-L1`.** L2 reached HLT at `0x1002` with interrupts enabled, no handler entries, and no progress past HLT. L1 queued vector `0x41`. The guest handler ran once and recorded `0x1003` on its interrupt stack: the instruction immediately after HLT. After `IRETQ`, the guest checked its stack pointer, recorded forward progress and reached the success HLT at `0x1039`.

![VM console showing one handler entry, the stacked post-HLT RIP, and resumed execution](images/irq-wake-022.png)

The [ledger](test-report.md#022--2026-11-24-local--one-virtual-interrupt-wakes-l2) preserves the first fixture failure and corrected run separately. To reproduce: `python lab/hv_queue.py run --rebuild irq-wake`. This is an emulated guest halt and virtual interrupt, not a physical CPU sleep or a timer test.

## 019–020 · 2026-11-24 · A 64-bit vCPU keeps its integer registers across exits

**Run 020 passed in `HV-SVM-L1`.** After each of two CPUID intercepts, L2 checked the four emulated replies and all twelve other integer registers, including RSP. Different values in the second round prevent a stale first-round frame from passing. Only after both checks did the guest set `RAX=0x50415353` and reach the success HLT.

![VM console showing two CPUID exits followed by the guest's success HLT and PASS marker](images/vcpu-gpr-020.png)

Run: `python lab/hv_queue.py run --rebuild vcpu-gpr`. The [ledger](test-report.md#020--2026-11-24-local--two-64-bit-register-round-trips) records the earlier assembler error separately from the live run. This is one vCPU on the nested 9950X lab; SIMD/FPU state, interrupt delivery and physical hardware were not tested.

## 018 · 2026-11-24 · Distinguishing an attempted write from a committed write

**PASS in `HV-SVM-L1`.** With writes allowed, L2 stored `0xA5` and reached HLT. With the same page read-only, L1 reported a write protection fault. The instruction at the saved RIP decoded as `MOV byte [0x2000], 0xA5`; its destination matched the fault address reported by the processor. A separate read of the backing byte showed `0x5A` both before and after the attempt.

![VM console showing the writable control, decoded protected store, and unchanged backing byte](images/forensic-write-018.png)

Run: `python lab/hv_queue.py run --rebuild forensic-write`. The queue stopped for first-time screen review. [Run 018](test-report.md#018--2026-11-24-local--forensic-write-protection) records the exact image and exit fields. This verifies one fixed 16-bit instruction under nested Hyper-V, not general-purpose instruction decoding.

## 017 · 2026-11-24 · One nested GPA flush for both processors

**PASS in `HV-SVM-L1`.** Both L2s read `0xA11A` at GPA `0x2000` and halted. With both stopped, L1 remapped the page. Processor 0 issued a single Hyper-V all-processor flush for the shared NPT root and received status `0`. On re-entry, neither processor requested a local flush. Both read `0xB22B`.

![Console showing the two L1 IDs, reads before and after the remap, and hypercall status zero](images/npt-broadcast-017.png)

Run: `python lab/hv_queue.py run --rebuild npt-broadcast`. Hyper-V did **not** advertise native AMD `INVLPGB` to the L1 bootstrap processor. This tests the Hyper-V interface, not a physical broadcast instruction or interruption of a running guest. The queue stopped for first-time screen review; [run 017](test-report.md#017--2026-11-24-local--one-all-processor-nested-gpa-flush) records the image and verdict.

## 015–016 · 2026-11-24 · Two L1 processors see the new frame

The earlier UEFI image could not start a second processor. The new `npt-cross` image uses Limine's multiprocessor handoff instead. Code running on each L1 processor reported its own APIC ID before either entered L2: **0 on the bootstrap processor and 1 on the application processor**.

Both processors read `0xA11A` from GPA `0x2000`. With both guests stopped, L1 replaced the backing frame. Each processor requested its own local flush and read `0xB22B` from the same address. All four reads reached the expected HLT. The [test report](test-report.md) distinguishes the guest result from the queue's first-time screen review.

![Two L1 processor IDs and four guest reads across the remap](images/npt-cross-015.png)

After reviewing that screen, we booted the halt-only image and then booted `npt-cross` again. Both profiles passed and the supervised queue reported COMPLETE.

## 011–013 · 2026-11-24 · Watch a regression batch and veto its next boot

The [supervised runner](../lab/README.md) booted four known-good images in sequence, matched each live guest console, then stopped on the cross-vCPU image's known SKIP. A second batch verified the operator control: after `npt-remap` passed, a stop request during the `l2` countdown ended the batch without mounting or starting `l2`. The remap guest was left on its success screen.

The [test report](test-report.md) distinguishes a stopped queue from a failing guest and links the independently captured [attention screen](images/queue-012-skip.png). Cross-vCPU invalidation remains unverified.

## 010 · 2026-11-24 · Cross-vCPU invalidation blocked before guest entry

The new test image booted in `HV-SVM-L1`, configured with two virtual processors and nested virtualization enabled. Its firmware could not locate UEFI MP Services, the interface the test uses to run a callback on a second processor. The result was **SKIP**, not a failed invalidation or a pass: neither processor executed the test guest.

![Run 010 console showing the missing MP Services protocol and skipped test](images/npt-cross-010.png)

The [test report](test-report.md) records the image hash, replay commands, earlier build failure and the evidence needed to close this gap. Run 008 remains the last verified remap and covers one vCPU only.

## 008 · 2026-11-24 · Same guest address, different backing frame

L2 read `0xA11A` from guest physical address `0x2000`. L1 then pointed the same read-only mapping at a second frame, requested a full TLB flush, and restarted the guest at the same load. L2 read `0xB22B`. Neither frame's contents changed between reads, and both runs reached the same HLT at `0x1003`.

![Run 008 console showing the two different guest register values at the same halt](images/npt-remap-008.png)

The [test report](test-report.md) records the image hash and replay commands. This verifies frame replacement on one nested vCPU, not invalidation across CPUs.

## 007 · 2026-11-24 · The same guest store succeeds, then faults

Run 004 checked the page tables in memory. Run 007 checked what happened when L2 actually used them. With the target page writable, the guest changed its byte from `0x5A` to `0xA5` and reached HLT. L1 restored `0x5A`, made that same page read-only, flushed the translation and restarted at the same instruction. This time the store produced a nested write protection fault at GPA `0x2000`; the byte stayed `0x5A`.

![Writable and read-only outcomes from the same L2 store](images/npt-write-007.png)

The [test report](test-report.md) records the exact ISO, commands and exit fields. Next test: replace the backing frame without changing the guest physical address and verify which frame the guest reads.

## 004–006 · 2026-11-24 · Check the nested page tables before entering L2

Both guests execute from one page at guest physical address `0x1000`. We extracted the table builder used by the firmware so a host program can inspect its output without entering a VM. The host test used different physical addresses for the tables and code, checked every slot, and found exactly one read-only leaf. Rebuilt halt and CPUID guests then reproduced their earlier results in Hyper-V.

The [test report](test-report.md) ties each run to the source commit, binary hash and [host output](npt-layout-004.txt), [halt screenshot](images/npt-005.png) or [resume screenshot](images/npt-006.png). **Still open:** neither guest attempted a store. A writable control and an observed nested protection fault on the read-only page are needed before claiming write enforcement.

## 003 · 2026-11-24 · Resume after CPUID

**Question:** Can L1 emulate an instruction and resume the same vCPU with all four result registers intact?

**Run:** `firmware\build.cmd cpuid`. With the lab VM off, mount and start the image using `lab\Boot-HvProbe.ps1 -CpuidResume` in elevated PowerShell.

**Result:** CPUID exit `0x72` at `0x100C`, leaf `0x400000FE`, subleaf `7`. The reported next RIP was `0x100E`. L2 checked EAX, EBX, ECX and EDX, wrote `0x50415353` (“PASS”), then halted at `0x1037` with exit `0x78`. Exactly two guest entries. The no-nRIP fallback was not exercised.

![L1 console showing the two exits, resume address and guest-generated PASS marker](images/cpuid-resume-console.png)

## 002 · 2026-11-24 · First L2 guest

**Question:** Can the UEFI application temporarily enable SVM, enter a guest and regain control on HLT?

**Run:** `firmware\build.cmd l2`; `lab\Boot-HvProbe.ps1 -L2Smoke` with the VM off. The fixed guest executed `MOV AX,4C32h; HLT` from a single read-only nested page.

**Result:** Guest `RAX=0x4C32`, `RIP=0x1003`, `EXITCODE=0x78`. The marker shows that the instruction before HLT actually ran.

![First nested VM exit with the expected halt code, marker and instruction address](images/l2-smoke-console.png)

## 001 · 2026-11-24 · Boot our own UEFI image

**Question:** Does our own x86-64 EFI application boot and see AMD SVM in the lab VM?

**Run:** `firmware\build.cmd`; `lab\Boot-HvProbe.ps1` from elevated PowerShell.

**Result:** UEFI console reported `AuthenticAMD`, `CPUID.80000001h:ECX=0x004003F7` and SVM revision `1`. This was a read-only capability probe; no L2 guest was launched.

![UEFI application reporting the CPU vendor and advertised SVM feature](images/uefi-probe-console.png)

---

**Adding an entry:** Put the next numbered entry at the top. Record the date, machine or VM, question, build/run command, observed result and any untested condition. Failures belong here too. For a screenshot, save a reviewed PNG under `journal/images/` and embed it with `![what the image proves](images/filename.png)`. Keep credentials, personal desktop content, VM disks and raw logs out of the repository.
