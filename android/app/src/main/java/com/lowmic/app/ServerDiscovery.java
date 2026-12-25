package com.lowmic.app;

import org.json.JSONObject;

import java.net.DatagramPacket;
import java.net.DatagramSocket;
import java.net.Inet4Address;
import java.net.InetAddress;
import java.net.InterfaceAddress;
import java.net.NetworkInterface;
import java.net.SocketTimeoutException;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Enumeration;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;

public final class ServerDiscovery {

    public static final class DiscoveredHost {
        public final String host;
        public final String ip;
        public final int udpPort;
        public final int tcpPort;

        public DiscoveredHost(String host, String ip, int udpPort, int tcpPort) {
            this.host = host;
            this.ip = ip;
            this.udpPort = udpPort;
            this.tcpPort = tcpPort;
        }

        public String label() {
            return host + " (" + ip + ")";
        }
    }

    public interface Callback {
        void onResults(List<DiscoveredHost> hosts);
    }

    public static void discoverAsync(Callback cb) {
        new Thread(() -> {
            List<DiscoveredHost> results = discoverSync(900);
            if (cb != null) {
                cb.onResults(results);
            }
        }, "lowmic-discover").start();
    }

    public static List<DiscoveredHost> discoverSync(int timeoutMs) {
        Map<String, DiscoveredHost> found = new LinkedHashMap<>();
        try (DatagramSocket sock = new DatagramSocket()) {
            sock.setBroadcast(true);
            sock.setSoTimeout(250);

            byte[] req = Protocol.DISCOVER_MAGIC.getBytes(StandardCharsets.UTF_8);

            // Broadcast to 255.255.255.255 and every active IPv4 interface broadcast address
            sendBroadcast(sock, req, InetAddress.getByName("255.255.255.255"));
            Enumeration<NetworkInterface> ifaces = NetworkInterface.getNetworkInterfaces();
            while (ifaces != null && ifaces.hasMoreElements()) {
                NetworkInterface nif = ifaces.nextElement();
                if (!nif.isUp() || nif.isLoopback()) continue;
                for (InterfaceAddress ia : nif.getInterfaceAddresses()) {
                    InetAddress bcast = ia.getBroadcast();
                    if (bcast instanceof Inet4Address) {
                        sendBroadcast(sock, req, bcast);
                    }
                }
            }

            long deadline = System.currentTimeMillis() + timeoutMs;
            byte[] buf = new byte[512];
            while (System.currentTimeMillis() < deadline) {
                DatagramPacket pkt = new DatagramPacket(buf, buf.length);
                try {
                    sock.receive(pkt);
                    String body = new String(pkt.getData(), 0, pkt.getLength(), StandardCharsets.UTF_8);
                    JSONObject obj = new JSONObject(body);
                    if ("lowmic".equals(obj.optString("app"))) {
                        String ip = pkt.getAddress().getHostAddress();
                        String host = obj.optString("host", "Linux PC");
                        int udpPort = obj.optInt("udpPort", Protocol.DEFAULT_UDP_PORT);
                        int tcpPort = obj.optInt("tcpPort", Protocol.DEFAULT_TCP_PORT);
                        if (ip != null) {
                            found.put(ip, new DiscoveredHost(host, ip, udpPort, tcpPort));
                        }
                    }
                } catch (SocketTimeoutException ignored) {
                    // keep polling until deadline
                } catch (Exception ignored) {
                    // ignore malformed packet
                }
            }
        } catch (Exception ignored) {
        }
        return new ArrayList<>(found.values());
    }

    private static void sendBroadcast(DatagramSocket sock, byte[] data, InetAddress addr) {
        try {
            sock.send(new DatagramPacket(data, data.length, addr, Protocol.DEFAULT_DISCOVER_PORT));
        } catch (Exception ignored) {
        }
    }
}
