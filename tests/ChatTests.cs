using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Net;
using System.Net.Sockets;
using System.Text;
using System.Threading;

public static class ChatTests
{
    private const byte Connect = 1, Welcome = 2, Chat = 3, Message = 4, Error = 5,
                       Disconnect = 6, Bye = 7;
    private const int Seed = 7596;

    private sealed class Frame
    {
        public byte Type;
        public int Sender, Seq, Bytes;
        public string Text;
    }

    private sealed class Peer : IDisposable
    {
        private readonly TcpClient client;
        private NetworkStream stream;
        public readonly int Id;
        public readonly double ConnectMs;
        public int SentBytes, ReadBytes;

        public Peer(int port, int id, int timeout, bool slow = false)
        {
            Id = id;
            client = new TcpClient { NoDelay = true, SendTimeout = timeout, ReceiveTimeout = timeout };
            if (slow) client.ReceiveBufferSize = 4096;
            try
            {
                var sw = Stopwatch.StartNew();
                client.Connect(IPAddress.Loopback, port);
                ConnectMs = sw.Elapsed.TotalMilliseconds;
                stream = client.GetStream();
            }
            catch { client.Close(); throw; }
        }

        public void Send(byte[] data, int start, int count)
        {
            stream.Write(data, start, count);
            SentBytes += count;
        }

        public void Send(byte type, int seq, string text = "")
        {
            var data = Encode(type, Id, seq, text);
            Send(data, 0, data.Length);
        }

        private byte[] ReadExact(int count)
        {
            byte[] data = new byte[count];
            int offset = 0;
            while (offset < count)
            {
                int n = stream.Read(data, offset, count - offset);
                Require(n != 0, "Unexpected EOF");
                offset += n;
            }
            ReadBytes += count;
            return data;
        }

        public Frame Read()
        {
            int size = Number(ReadExact(4), 0);
            Require(size >= 12 && size <= 4108, "Invalid server length");
            var data = ReadExact(size);
            Require(data[0] == 1 && data[2] == 0 && data[3] == 0, "Invalid server header");
            return new Frame { Type = data[1], Sender = Number(data, 4), Seq = Number(data, 8),
                Text = Encoding.UTF8.GetString(data, 12, size - 12), Bytes = size + 4 };
        }

        public void Register()
        {
            Send(Connect, 1);
            var frame = Read();
            Require(frame.Type == Welcome && frame.Sender == 0 && frame.Seq == 1 && frame.Text == "",
                    "Missing WELCOME");
        }

        public void Quit(int seq)
        {
            Send(Disconnect, seq);
            var frame = Read();
            Require(frame.Type == Bye && frame.Sender == 0 && frame.Seq == seq && frame.Text == "",
                    "Missing BYE");
            ExpectEof();
        }

        public void ExpectEof()
        {
            Require(stream.ReadByte() == -1, "Expected EOF");
        }

        public bool Pending { get { return stream.DataAvailable; } }
        public void Reset()
        {
            // Close the raw socket before NetworkStream can send an orderly FIN.
            client.Client.LingerState = new LingerOption(true, 0);
            client.Client.Close(0);
        }
        public void Dispose() { client.Close(); }
    }

    private static void Require(bool ok, string message)
    {
        if (!ok) throw new InvalidOperationException(message);
    }

    private static int Number(byte[] data, int offset)
    {
        return IPAddress.NetworkToHostOrder(BitConverter.ToInt32(data, offset));
    }

    private static byte[] Encode(byte type, int id, int seq, string text)
    {
        var body = Encoding.UTF8.GetBytes(text);
        var frame = new byte[16 + body.Length];
        Array.Copy(BitConverter.GetBytes(IPAddress.HostToNetworkOrder(12 + body.Length)), frame, 4);
        frame[4] = 1;
        frame[5] = type;
        Array.Copy(BitConverter.GetBytes(IPAddress.HostToNetworkOrder(id)), 0, frame, 8, 4);
        Array.Copy(BitConverter.GetBytes(IPAddress.HostToNetworkOrder(seq)), 0, frame, 12, 4);
        Array.Copy(body, 0, frame, 16, body.Length);
        return frame;
    }

    private static void CheckMessage(Frame frame, int sender, int seq, string text)
    {
        Require(frame.Type == Message && frame.Sender == sender && frame.Seq == seq && frame.Text == text,
                "MESSAGE missing, invalid, or out of order");
    }

    private static string F(double value) { return value.ToString("F6", CultureInfo.InvariantCulture); }

    private static void Bench(int port, int timeout, int clients, int repeats, int count, StreamWriter csv)
    {
        for (int run = 1; run <= repeats; ++run)
        {
            var peers = new List<Peer>();
            int sent = 0, received = 0, successful = 0, errors = 0, timeouts = 0, rx = 0, tx = 0;
            double echoMs = 0, connectMs = 0;
            var random = new Random(Seed);
            var clock = new Stopwatch();
            try
            {
                for (int i = 0; i < clients; ++i)
                {
                    var peer = new Peer(port, i + 1, timeout);
                    peers.Add(peer);
                    peer.Register();
                    connectMs += peer.ConnectMs;
                }
                var order = new int[clients];
                var texts = new string[clients];
                var sentAt = new long[clients];
                clock.Start();
                for (int round = 0; round < count; ++round)
                {
                    int seq = round + 2;
                    for (int k = 0; k < clients; ++k)
                    {
                        int i = (round + k) % clients;
                        order[k] = i;
                        texts[i] = "S068:" + random.Next().ToString("D10", CultureInfo.InvariantCulture) +
                                   new string((char)('a' + i), 111);
                        sentAt[i] = Stopwatch.GetTimestamp();
                        peers[i].Send(Chat, seq, texts[i]);
                        ++sent;
                        tx += 16 + texts[i].Length;
                    }

                    foreach (int index in order)
                    {
                        var seen = new HashSet<int>();
                        for (int k = 0; k < clients; ++k)
                        {
                            var frame = peers[index].Read();
                            ++received;
                            rx += frame.Bytes;
                            Require(frame.Sender >= 1 && frame.Sender <= clients && seen.Add(frame.Sender),
                                    "Unexpected or duplicate sender");
                            CheckMessage(frame, frame.Sender, seq, texts[frame.Sender - 1]);
                            ++successful;
                            if (frame.Sender == index + 1)
                                echoMs += (Stopwatch.GetTimestamp() - sentAt[index]) * 1000.0 / Stopwatch.Frequency;
                        }
                    }
                }
                clock.Stop();
                foreach (var peer in peers) peer.Quit(count + 2);
            }
            catch (Exception exception)
            {
                clock.Stop();
                var socket = (exception as SocketException) ?? (exception.InnerException as SocketException);
                if (socket != null && socket.SocketErrorCode == SocketError.TimedOut) ++timeouts;
                else ++errors;
                Console.Error.WriteLine(exception.Message);
            }
            finally { foreach (var peer in peers) peer.Dispose(); }

            double elapsed = clock.Elapsed.TotalMilliseconds;
            csv.WriteLine(string.Join(",", new object[] {
                "068-" + clients + "-" + run, "068", Seed, clients, run, count, sent,
                clients * clients * count, received, successful, errors, timeouts, tx, rx, F(elapsed),
                F(sent == 0 ? 0 : echoMs / sent), F(peers.Count == 0 ? 0 : connectMs / peers.Count),
                F(elapsed == 0 ? 0 : successful * 1000.0 / elapsed)
            }));
            csv.Flush();
            Console.WriteLine("{0} clients / run {1}: {2} deliveries, {3:F2} ms",
                              clients, run, successful, elapsed);
            Require(errors == 0 && timeouts == 0 && successful == clients * clients * count,
                    "Experiment failed; consult CSV and server log");
        }
    }

    private static void ExpectError(Peer peer, int seq, string text)
    {
        var frame = peer.Read();
        Require(frame.Type == Error && frame.Sender == 0 && frame.Seq == seq && frame.Text == text,
                "Expected ERROR " + text);
    }

    private static void Check(int port, int timeout, string output)
    {
        using (var log = new StreamWriter(output))
        using (var a = new Peer(port, 1, timeout))
        using (var b = new Peer(port, 2, timeout))
        {
            a.Register();
            b.Register();
            using (var duplicate = new Peer(port, 1, timeout))
            {
                duplicate.Send(Connect, 1);
                ExpectError(duplicate, 1, "ID_IN_USE");
                duplicate.ExpectEof();
            }
            log.WriteLine("PASS duplicate id -> ERROR ID_IN_USE, EOF");

            var split = Encode(Chat, 1, 2, "split");
            a.Send(split, 0, 2);
            Thread.Sleep(100);
            Require(!b.Pending, "Premature delivery after partial length");
            a.Send(split, 2, 6);
            Thread.Sleep(100);
            Require(!b.Pending, "Premature delivery after partial header");
            a.Send(split, 8, split.Length - 8);
            CheckMessage(a.Read(), 1, 2, "split");
            CheckMessage(b.Read(), 1, 2, "split");
            log.WriteLine("PASS fragmented length/header -> one complete MESSAGE per client");

            var first = Encode(Chat, 1, 3, "first");
            var second = Encode(Chat, 1, 4, "second");
            var joined = new byte[first.Length + second.Length];
            first.CopyTo(joined, 0);
            second.CopyTo(joined, first.Length);
            a.Send(joined, 0, joined.Length);
            foreach (var peer in new[] { a, b })
            {
                CheckMessage(peer.Read(), 1, 3, "first");
                CheckMessage(peer.Read(), 1, 4, "second");
            }
            log.WriteLine("PASS two frames in one write -> two ordered MESSAGE frames");

            a.Send(99, 5);
            ExpectError(a, 5, "UNKNOWN_TYPE");
            a.Send(Chat, 5, "duplicate");
            ExpectError(a, 5, "BAD_SEQUENCE");
            a.Send(Chat, 6, "recovered");
            CheckMessage(a.Read(), 1, 6, "recovered");
            CheckMessage(b.Read(), 1, 6, "recovered");
            log.WriteLine("PASS unknown type and repeated seq -> ERROR; valid request still works");

            using (var malformed = new Peer(port, 3, timeout))
            {
                byte[] data = { 0, 1, 0, 1 };
                malformed.Send(data, 0, data.Length);
                ExpectError(malformed, 0, "BAD_LENGTH");
                malformed.ExpectEof();
            }
            log.WriteLine("PASS oversized length -> ERROR BAD_LENGTH, EOF");

            using (var idle = new Peer(port, 3, timeout))
            {
                ExpectError(idle, 0, "CONNECT_TIMEOUT");
                idle.ExpectEof();
            }
            using (var stalled = new Peer(port, 3, timeout))
            {
                stalled.Register();
                stalled.Send(split, 0, 2);
                ExpectError(stalled, 0, "FRAME_TIMEOUT");
                stalled.ExpectEof();
            }
            log.WriteLine("PASS incomplete login or frame -> ERROR and EOF");

            using (var reset = new Peer(port, 3, timeout))
            {
                reset.Register();
                reset.Reset();
            }
            Thread.Sleep(100);
            a.Send(Chat, 7, "after reset");
            CheckMessage(a.Read(), 1, 7, "after reset");
            CheckMessage(b.Read(), 1, 7, "after reset");
            using (var recovered = new Peer(port, 3, timeout))
            {
                recovered.Register();
                recovered.Quit(2);
            }
            log.WriteLine("PASS TCP reset -> remaining clients work and id can reconnect");

            using (var slow = new Peer(port, 4, timeout, true))
            {
                slow.Register();
                var full = new string('x', 4096);
                var watch = Stopwatch.StartNew();
                for (int seq = 8; seq < 136; ++seq)
                {
                    a.Send(Chat, seq, full);
                    CheckMessage(a.Read(), 1, seq, full);
                    CheckMessage(b.Read(), 1, seq, full);
                }
                log.WriteLine("PASS slow client reads nothing; 256/256 fast deliveries in " +
                              F(watch.Elapsed.TotalMilliseconds) + " ms");
            }

            a.Quit(136);
            b.Quit(2);
            log.WriteLine("PASS DISCONNECT -> BYE and orderly EOF");
        }
    }
    private static ProcessStartInfo StartInfo(string exe, string arguments)
    {
        return new ProcessStartInfo(exe, arguments) {
            UseShellExecute = false, CreateNoWindow = true,
            RedirectStandardOutput = true, RedirectStandardError = true,
            StandardOutputEncoding = Encoding.UTF8, StandardErrorEncoding = Encoding.UTF8
        };
    }

    private static void WithServer(string binary, int port, int lifetime, int timeout, bool quiet,
                                   string log, Action action)
    {
        string args = "--port " + port + " --run-ms " + lifetime + " --timeout-ms " + timeout;
        if (quiet) args += " --quiet";
        using (var file = new StreamWriter(log))
        using (var started = new ManualResetEventSlim())
        using (var process = new Process { StartInfo = StartInfo(binary, args) })
        {
            process.OutputDataReceived += (sender, e) => {
                if (e.Data == null) return;
                lock (file) file.WriteLine(e.Data);
                if (e.Data.Contains(" START ")) started.Set();
            };
            process.ErrorDataReceived += (sender, e) => {
                if (e.Data != null) lock (file) file.WriteLine(e.Data);
            };
            process.Start();
            try
            {
                process.BeginOutputReadLine();
                process.BeginErrorReadLine();
                var timer = Stopwatch.StartNew();
                while (!started.Wait(50))
                    Require(!process.HasExited && timer.ElapsedMilliseconds < 5000, "Server startup failed");
                action();
                Require(process.WaitForExit(lifetime + 2000), "Server shutdown timeout");
                process.WaitForExit();
                Require(process.ExitCode == 0, "Server exited with an error");
            }
            finally
            {
                if (!process.HasExited) { process.Kill(); process.WaitForExit(); }
            }
        }
        Require(File.ReadAllText(log).Contains(" STOP "), "Server did not stop cleanly");
    }

    private static string Record(string exe, string args, string output, int expected)
    {
        using (var p = Process.Start(StartInfo(exe, args)))
        {
            var stdout = p.StandardOutput.ReadToEndAsync();
            var stderr = p.StandardError.ReadToEndAsync();
            if (!p.WaitForExit(8000))
            {
                p.Kill();
                p.WaitForExit();
                throw new InvalidOperationException("Child did not exit: " + exe);
            }
            var log = stdout.Result + stderr.Result;
            File.WriteAllText(output, log);
            Require(p.ExitCode == expected, "Unexpected exit code: " + log);
            return log;
        }
    }

    private static int Option(string value, int fallback, int min, int max)
    {
        int n = string.IsNullOrEmpty(value) ? fallback : int.Parse(value, CultureInfo.InvariantCulture);
        Require(n >= min && n <= max, "Numeric argument out of range: " + n);
        return n;
    }

    public static void Run(string tests, string binaries, string output, string configurations,
                           string messages, string runs, string mode, string selectedPort)
    {
        if (string.IsNullOrEmpty(binaries)) binaries = Path.Combine(tests, @"..\bin\ARM64\Release");
        if (string.IsNullOrEmpty(output)) output = Path.Combine(tests, @"..\results");
        if (string.IsNullOrEmpty(configurations)) configurations = "3,5,8";
        if (string.IsNullOrEmpty(mode)) mode = "all";
        Require(mode == "all" || mode == "bench" || mode == "check", "Mode must be all, bench or check");
        int count = Option(messages, 100, 1, 1000);
        int repeats = Option(runs, 3, 1, 20);
        int port = Option(selectedPort, 20068, 20000, 29999);
        var clients = Array.ConvertAll(configurations.Split(','), item => Option(item, 3, 2, 32));
        Require(new HashSet<int>(clients).Count == clients.Length, "Duplicate client counts");
        Directory.CreateDirectory(output);

        string server = Path.GetFullPath(Path.Combine(binaries, "server.exe"));
        string client = Path.GetFullPath(Path.Combine(binaries, "client.exe"));
        if (mode == "all" || mode == "bench")
        {
            int budget = Math.Min(600000, Math.Max(12000, clients.Length * repeats * count * 4));
            using (var csv = new StreamWriter(Path.Combine(output, "benchmark.csv"), false, Encoding.UTF8))
            {
                csv.WriteLine("run_id,student_id,seed,clients,repeat,messages_per_client,sent,expected,received,successful,errors,timeouts,tx_bytes,rx_bytes,elapsed_ms,echo_mean_ms,connect_mean_ms,deliveries_per_second");
                WithServer(server, port, budget, 5000, true, Path.Combine(output, "server-bench.log"), () => {
                    foreach (int n in clients) Bench(port, 5000, n, repeats, count, csv);
                });
            }
        }
        if (mode == "all" || mode == "check")
        {
            string log = Path.Combine(output, "server-check.log");
            string checks = Path.Combine(output, "checks.txt");
            WithServer(server, port, 8000, 1200, false, log, () => {
                Check(port, 3500, checks);
                string clientLog = Record(client, "--id 68 --count 3 --timeout-ms 2500 --port " + port,
                                          Path.Combine(output, "client-demo.log"), 0);
                Require(clientLog.Contains("ECHO seq=4 OK") && clientLog.Contains("RECV seq=5 BYE"),
                        "Native client did not complete its exchange");
                Record(server, "--port " + port, Path.Combine(output, "port-busy.log"), 1);
            });

            var lines = File.ReadAllLines(log);
            Require(Array.Exists(lines, line => line.Contains(" id=4 ") && line.Contains("QUEUE_LIMIT")),
                    "Slow peer did not hit the queue limit");
            Require(Array.Exists(lines, line => line.Contains(" id=3 ") && line.Contains("WSA=10054")),
                    "TCP reset was not logged as WSAECONNRESET");
            File.AppendAllText(checks, "PASS slow peer queue limit and WSAECONNRESET confirmed in server log" + Environment.NewLine);
            Record(client, "--id 68 --count 1 --timeout-ms 2500 --port " + port,
                   Path.Combine(output, "server-offline.log"), 1);
            File.AppendAllText(checks, "PASS native client smoke test, occupied port, unavailable server" + Environment.NewLine);
            Console.Write(File.ReadAllText(checks));
        }
    }

}
