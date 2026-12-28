/**
 * @file qb/io/uri.cpp
 * @brief Implementation of the URI parser and manipulator
 *
 * This file contains the implementation of the uri class which provides
 * parsing and manipulation of Uniform Resource Identifiers (URIs).
 * It handles scheme, authority, path, query, and fragment components
 * according to RFC 3986.
 *
 * @author qb - C++ Actor Framework
 * @copyright Copyright (c) 2011-2026 qb - isndev (cpp.actor)
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *         http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 * @ingroup IO
 */

#include <qb/io/uri.h>
#include <qb/utility/branch_hints.h>
#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <cstring>
#include <limits>
#include <utility>

namespace qb::io {
DISABLE_WARNING_PUSH
DISABLE_WARNING_NARROWING
const signed char uri::tbl[256] = {-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
                                   -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, 0,  1,  2,  3,
                                   4,  5,  6,  7,  8,  9,  -1, -1, -1, -1, -1, -1, -1, 10, 11, 12, 13, 14, 15, -1, -1, -1, -1, -1, -1, -1,
                                   -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, 10, 11, 12, 13, 14, 15, -1,
                                   -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
                                   -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
                                   -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
                                   -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
                                   -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
                                   -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1};
DISABLE_WARNING_POP

// Standard ports for common schemes. The compiler builds what the library reads, default_port_text and its index below: a
// uri at namespace scope is parsed before main, and one that a static object's destructor makes is parsed after it, when a
// table with a constructor may not be built yet, or may be gone (Huly QB-1284). A scheme has one line, in lower case.
// `inline`, and read in consteval functions alone: no object of the library holds these lines.
inline constexpr std::pair<std::string_view, std::string_view> default_ports[] = {
    // Web, HTTP and related protocols
    {"h2", "443"},
    {"h3", "443"},
    {"http", "80"},
    {"http2", "443"},
    {"https", "443"},
    {"quic", "443"},
    {"quic-transport", "443"},
    {"tls", "443"},
    {"ws", "80"},
    {"wss", "443"},

    // API services and integration
    {"acme", "443"},
    {"api", "80"},
    {"apis", "443"},
    {"graphql", "80"},
    {"graphqls", "443"},
    {"grpc", "50051"},
    {"grpcs", "50051"},
    {"rest", "80"},
    {"rests", "443"},
    {"thrift", "9090"},
    {"thrifts", "9090"},
    {"webdav", "80"},
    {"websocket", "80"},
    {"websockets", "443"},

    // Email, messaging and collaboration
    {"imap", "143"},
    {"imap2", "143"},
    {"imap4", "143"},
    {"imaps", "993"},
    {"imaps4", "993"},
    {"jitsi", "443"},
    {"meet", "443"},
    {"pop", "110"},
    {"pop3", "110"},
    {"pop3s", "995"},
    {"pops", "995"},
    {"pops3", "995"},
    {"rtm", "443"},
    {"signal", "443"},
    {"smtp", "25"},
    {"smtps", "465"},
    {"stmp", "25"},
    {"submission", "587"},
    {"teams", "443"},
    {"zoom", "443"},

    // Queue services and distributed messaging
    {"activemq", "61616"},
    {"amqp", "5672"},
    {"amqp-ws", "5673"},
    {"amqp-wss", "5673"},
    {"amqps", "5671"},
    {"beanstalkd", "11300"},
    {"celery", "6379"},
    {"chronicle", "0"},
    {"debezium", "8083"},
    {"eventstore", "2113"},
    {"eventhubs", "443"},
    {"gearman", "4730"},
    {"jgroups", "7800"},
    {"jms", "61616"},
    {"kafka", "9092"},
    {"kafka-connect", "8083"},
    {"kafka-jmx", "9999"},
    {"kafka-rest", "8082"},
    {"kafka-schema", "8081"},
    {"kinesis", "443"},
    {"mqtt", "1883"},
    {"mqtt-cluster", "1883"},
    {"mqtt-tls", "8883"},
    {"mqtt-ws", "8080"},
    {"mqtt-wss", "8081"},
    {"mqtts", "8883"},
    {"nanomsg", "5555"},
    {"nats", "4222"},
    {"nats-mgmt", "8222"},
    {"nats-monitoring", "8222"},
    {"nng", "5555"},
    {"pubsub", "443"},
    {"pulsar", "6650"},
    {"pulsars", "6651"},
    {"rabbitmq", "5672"},
    {"rabbitmq-management", "15672"},
    {"rq", "6379"},
    {"sidekiq", "6379"},
    {"sns", "443"},
    {"solace", "55555"},
    {"sqs", "443"},
    {"stomp", "61613"},
    {"zeromq", "5555"},
    {"zmq", "5555"},
    {"zmq-dealer", "5559"},
    {"zmq-pub", "5556"},
    {"zmq-rep", "5560"},
    {"zmq-req", "5559"},
    {"zmq-router", "5560"},
    {"zmq-sub", "5557"},

    // Databases and storage
    {"arangodb", "8529"},
    {"aurora", "3306"},
    {"bigtable", "443"},
    {"cassandra", "9042"},
    {"cassandra-jmx", "7199"},
    {"clickhouse", "8123"},
    {"cockroach", "26257"},
    {"cockroachdb", "26257"},
    {"cosmosdb", "443"},
    {"couchbase", "8091"},
    {"couchbases", "18091"},
    {"couchdb", "5984"},
    {"crdb", "26257"},
    {"db", "3306"},
    {"db2", "50000"},
    {"dbase", "0"},
    {"druid", "8082"},
    {"duckdb", "0"},
    {"dynamodb", "443"},
    {"firestore", "443"},
    {"graphdb", "7200"},
    {"greenplum", "5432"},
    {"hazelcast", "5701"},
    {"hbase", "16000"},
    {"hbase-jmx", "10101"},
    {"hive", "10000"},
    {"ignite", "10800"},
    {"impala", "21050"},
    {"influxdb", "8086"},
    {"janusgraph", "8182"},
    {"kairosdb", "8080"},
    {"kudu", "8051"},
    {"kylin", "7070"},
    {"mariadb", "3306"},
    {"memsql", "3306"},
    {"monetdb", "50000"},
    {"mongo", "27017"},
    {"mongodb", "27017"},
    {"mssql", "1433"},
    {"mysql", "3306"},
    {"neo4j", "7687"},
    {"neptune", "8182"},
    {"nosql", "27017"},
    {"opentsdb", "4242"},
    {"oracle", "1521"},
    {"orientdb", "2424"},
    {"pinot", "9000"},
    {"postgres", "5432"},
    {"postgresql", "5432"},
    {"presto", "8080"},
    {"psql", "5432"},
    {"questdb", "8812"},
    {"realm", "0"},
    {"redis", "6379"},
    {"rethinkdb", "28015"},
    {"riak", "8087"},
    {"singlestore", "3306"},
    {"spanner", "443"},
    {"sql", "3306"},
    {"sqlite", "0"},
    {"sqlserver", "1433"},
    {"stardog", "5820"},
    {"surrealdb", "8000"},
    {"sybase", "5000"},
    {"teradata", "1025"},
    {"tidb", "4000"},
    {"timescaledb", "5432"},
    {"trino", "8080"},
    {"vectorwise", "27000"},
    {"vertica", "5433"},
    {"yugabyte", "5433"},

    // Cloud, serverless and infrastructure
    {"aws-iot", "8883"},
    {"azure-blob", "443"},
    {"azure-compute", "443"},
    {"azure-functions", "443"},
    {"azure-iot", "8883"},
    {"azure-iot-hub", "8883"},
    {"azure-storage", "443"},
    {"calico", "179"},
    {"cilium", "9962"},
    {"cloud-init", "80"},
    {"cloud-run", "443"},
    {"cloudflare", "443"},
    {"cloudfront", "443"},
    {"cloudwatch", "443"},
    {"consul", "8500"},
    {"consul-dns", "8600"},
    {"containerd", "0"},
    {"coredns", "53"},
    {"cri", "0"},
    {"crio", "0"},
    {"dcos", "80"},
    {"docker", "2375"},
    {"docker-s", "2376"},
    {"ec2", "443"},
    {"ecs", "443"},
    {"eks", "443"},
    {"etcd", "2379"},
    {"etcd-client", "2379"},
    {"etcd-peer", "2380"},
    {"gce", "443"},
    {"gcf", "443"},
    {"gcs", "443"},
    {"gke", "443"},
    {"google-iot", "8883"},
    {"heroku", "443"},
    {"istio", "15010"},
    {"istio-citadel", "8060"},
    {"istio-pilot", "15011"},
    {"k8s", "6443"},
    {"kube-api", "6443"},
    {"kube-controller", "10257"},
    {"kube-dns", "53"},
    {"kube-proxy", "10256"},
    {"kube-scheduler", "10259"},
    {"kubelet", "10250"},
    {"kubernetes", "6443"},
    {"lambda", "443"},
    {"netlify", "443"},
    {"netlify-cms", "8081"},
    {"nomad", "4646"},
    {"nomad-http", "4646"},
    {"oss", "443"},
    {"rancher", "80"},
    {"ranchers", "443"},
    {"render", "443"},
    {"s3", "443"},
    {"s3-global", "443"},
    {"s3-regional", "443"},
    {"swarm", "2377"},
    {"vault", "8200"},
    {"vercel", "443"},
    {"weave", "6783"},

    // Monitoring, metrics and logging
    {"appdynamics", "443"},
    {"collectd", "25826"},
    {"cortex", "9009"},
    {"datadog", "443"},
    {"dynatrace", "443"},
    {"elastic-apm", "8200"},
    {"filebeat", "5066"},
    {"fluentbit", "2020"},
    {"fluentd", "24224"},
    {"ganglia", "8649"},
    {"gelf", "12201"},
    {"grafana", "3000"},
    {"grafana-live", "3000"},
    {"graphite", "2003"},
    {"graphite-web", "8080"},
    {"graylog", "9000"},
    {"heartbeat", "5066"},
    {"icinga2", "5665"},
    {"jaeger-agent", "6831"},
    {"jaeger-collector", "14250"},
    {"jaeger-query", "16686"},
    {"kapacitor", "9092"},
    {"kibana", "5601"},
    {"logstash", "5044"},
    {"loki", "3100"},
    {"metricbeat", "5066"},
    {"nagios", "5666"},
    {"newrelic", "443"},
    {"opentelemetry", "4317"},
    {"prometheus", "9090"},
    {"prometheus-alertmanager", "9093"},
    {"prometheus-pushgateway", "9091"},
    {"rsyslog", "514"},
    {"sentry", "443"},
    {"splunk", "8089"},
    {"splunkd", "8089"},
    {"stackdriver", "443"},
    {"statsd", "8125"},
    {"syslog", "514"},
    {"systemd-journal", "19532"},
    {"telegraf", "8186"},
    {"thanos", "10901"},
    {"zabbix", "10051"},
    {"zabbix-agent", "10050"},
    {"zenoss", "8080"},
    {"zipkin", "9411"},

    // Blockchain, crypto and decentralized systems
    {"arweave", "1984"},
    {"avalanche", "9650"},
    {"bitcoin", "8333"},
    {"bitcoin-testnet", "18333"},
    {"cardano", "3001"},
    {"chain", "1798"},
    {"chainlink", "8090"},
    {"cosmos", "26656"},
    {"dat", "3282"},
    {"eos", "8888"},
    {"ethereum", "30303"},
    {"ethereum-rpc", "8545"},
    {"filecoin", "6000"},
    {"gun", "8765"},
    {"holochain", "8888"},
    {"hyperledger", "7050"},
    {"ipfs", "5001"},
    {"ipfs-api", "5001"},
    {"ipfs-gateway", "8080"},
    {"ipns", "8080"},
    {"lightning", "9735"},
    {"monero", "18080"},
    {"polkadot", "9933"},
    {"ripple", "51235"},
    {"sia", "9980"},
    {"solana", "8899"},
    {"ssb", "8008"},
    {"stellar", "11625"},
    {"storj", "7777"},
    {"tron", "18888"},

    // Telephony and real-time communications
    {"asterisk", "5060"},
    {"freepbx", "5060"},
    {"h323", "1720"},
    {"janus", "8188"},
    {"pbx", "5060"},
    {"sccp", "2000"},
    {"sip", "5060"},
    {"sips", "5061"},
    {"sipml", "5060"},
    {"skinny", "2000"},
    {"webrtc", "443"},

    // Media streaming and entertainment
    {"airplay", "7000"},
    {"ampache", "80"},
    {"apple-music", "443"},
    {"chromecast", "8008"},
    {"dash", "80"},
    {"dashs", "443"},
    {"disney", "443"},
    {"dlna", "8200"},
    {"emby", "8096"},
    {"hls", "80"},
    {"hlss", "443"},
    {"hulu", "443"},
    {"icecast", "8000"},
    {"jellyfin", "8096"},
    {"kodi", "8080"},
    {"last-fm", "443"},
    {"mediawiki", "80"},
    {"miracast", "7236"},
    {"mms", "1755"},
    {"mmsh", "80"},
    {"mmst", "1755"},
    {"netflix", "443"},
    {"pandora", "443"},
    {"plex", "32400"},
    {"roku", "8060"},
    {"rtmp", "1935"},
    {"rtmps", "1936"},
    {"shoutcast", "8000"},
    {"sonos", "1400"},
    {"soundcloud", "443"},
    {"spotify", "4070"},
    {"spotify-connect", "4070"},
    {"tidal", "443"},
    {"twitch", "443"},
    {"upnp-av", "8200"},
    {"youtube", "443"},

    // Social and federated networks
    {"activitypub", "443"},
    {"fediverse", "443"},
    {"gitlab", "80"},
    {"gitlabs", "443"},
    {"mastodon", "443"},
    {"matrix", "8008"},
    {"matrixcs", "8448"},
    {"matrixs", "8448"},
    {"peertube", "443"},
    {"pixelfed", "443"},

    // DevOps platforms, CI/CD, deployment
    {"airflow", "8080"},
    {"artifactory", "8081"},
    {"chef", "10002"},
    {"jenkins", "8080"},
    {"nexus", "8081"},
    {"puppet", "8140"},
    {"puppet-ca", "8140"},
    {"salt", "4505"},
    {"sonar", "9000"},
    {"sonarqube", "9000"},
    {"traefik", "8080"},

    // File systems and network storage
    {"afp", "548"},
    {"c-span", "265"},
    {"caldav", "80"},
    {"caldavs", "443"},
    {"carddav", "80"},
    {"carddavs", "443"},
    {"ceph", "6789"},
    {"cephfs", "6789"},
    {"cifs", "445"},
    {"davs", "443"},
    {"dfs", "1058"},
    {"gluster", "24007"},
    {"gpfs", "1191"},
    {"hdfs", "8020"},
    {"hdfs-datanode", "50010"},
    {"hdfs-namenode", "8020"},
    {"lustre", "988"},
    {"nfs", "2049"},
    {"rsync", "873"},
    {"smb", "445"},

    // Transfer and transport protocols
    {"bbftp", "5021"},
    {"bittorrent", "6881"},
    {"ftp", "21"},
    {"ftps", "990"},
    {"ftps-ssl", "990"},
    {"gridftp", "2811"},
    {"napster", "8888"},
    {"sctp", "0"},
    {"sftp", "22"},
    {"sftp-ssh", "22"},
    {"ssh", "22"},
    {"ssh-agent", "22"},
    {"ssh-ftp", "115"},
    {"tcp", "0"},
    {"udt", "9000"},
    {"udp", "0"},
    {"unix", "0"},

    // Security, authentication and access control
    {"cas", "8443"},
    {"cryptoki", "3001"},
    {"crl", "80"},
    {"diameter", "3868"},
    {"dnscrypt", "443"},
    {"dns-over-https", "443"},
    {"dns-over-quic", "853"},
    {"dns-over-tls", "853"},
    {"doh", "443"},
    {"doq", "853"},
    {"dot", "853"},
    {"dtls", "443"},
    {"fido", "443"},
    {"hsm", "1500"},
    {"kadmin", "749"},
    {"kerberos", "88"},
    {"kerberos-adm", "749"},
    {"kerberos4", "750"},
    {"kpasswd", "464"},
    {"krb5", "88"},
    {"ldap", "389"},
    {"ldaps", "636"},
    {"ldap-start-tls", "389"},
    {"ntlm", "445"},
    {"oauth", "443"},
    {"oauth2", "443"},
    {"ocsp", "80"},
    {"oidc", "443"},
    {"openid", "443"},
    {"pkcs11", "3001"},
    {"radius", "1812"},
    {"radius-acct", "1813"},
    {"saml", "443"},
    {"scep", "80"},
    {"spnego", "88"},
    {"tacacs", "49"},
    {"u2f", "443"},
    {"webauthn", "443"},
    {"xacml", "443"},
    {"yubikey", "443"},

    // IoT, home automation and industrial protocols
    {"alexa", "443"},
    {"arduino-ota", "8266"},
    {"bacnet", "47808"},
    {"bacnet-ip", "47808"},
    {"ble", "0"},
    {"blynk", "9443"},
    {"bluetooth", "0"},
    {"canopen", "1740"},
    {"cip", "44818"},
    {"coap", "5683"},
    {"coaps", "5684"},
    {"coap-ws", "8080"},
    {"coap-wss", "4443"},
    {"devicenet", "2222"},
    {"dnp3", "20000"},
    {"doip-data", "13400"},
    {"edgex", "48080"},
    {"enip", "44818"},
    {"enocean", "11000"},
    {"esphome", "6052"},
    {"frigate", "5000"},
    {"google-home", "8008"},
    {"home-bridge", "8581"},
    {"homeassistant", "8123"},
    {"homematic", "2001"},
    {"homeseer", "80"},
    {"homey", "80"},
    {"hubitat", "80"},
    {"hue", "443"},
    {"iec61850", "102"},
    {"ifttt", "443"},
    {"insteon", "25105"},
    {"iobroker", "8081"},
    {"knx", "3671"},
    {"knxs", "3671"},
    {"lifx", "56700"},
    {"lora", "8000"},
    {"lorawan", "8000"},
    {"lutron", "8083"},
    {"modbus", "502"},
    {"modbus-tcp", "502"},
    {"modbus-udp", "502"},
    {"node-red", "1880"},
    {"onvif", "80"},
    {"opc-ua", "4840"},
    {"opc-ua-s", "4843"},
    {"openhab", "8080"},
    {"platformio", "8008"},
    {"profinet", "34962"},
    {"sigfox", "1234"},
    {"siri", "443"},
    {"smartthings", "443"},
    {"tasmota", "80"},
    {"thingsboard", "8080"},
    {"thingspeak", "80"},
    {"thread", "19789"},
    {"tuya", "6668"},
    {"vera", "3480"},
    {"wink", "443"},
    {"wyze", "8888"},
    {"z-wave", "44123"},
    {"zigbee", "17756"},
    {"zigbee2mqtt", "8080"},
    {"zwave", "44123"},

    // Web servers, frameworks and CMS
    {"apache", "80"},
    {"contentful", "443"},
    {"deno", "8000"},
    {"django", "8000"},
    {"drupal", "80"},
    {"flask", "5000"},
    {"ghost", "2368"},
    {"iis", "80"},
    {"jetty", "8080"},
    {"joomla", "80"},
    {"magento", "80"},
    {"nginx", "80"},
    {"nodejs", "3000"},
    {"prismic", "443"},
    {"rails", "3000"},
    {"sanity", "443"},
    {"shopify", "443"},
    {"spring", "8080"},
    {"squarespace", "443"},
    {"strapi", "1337"},
    {"tomcat", "8080"},
    {"webflow", "443"},
    {"wix", "443"},
    {"wordpress", "80"},

    // Science, research and high-performance computing
    {"beowulf", "1975"},
    {"boinc", "31416"},
    {"colab", "8081"},
    {"condor", "9618"},
    {"dask", "8786"},
    {"flink", "8081"},
    {"folding", "36330"},
    {"globus", "2811"},
    {"grid", "2119"},
    {"hadoop", "8020"},
    {"jupyter", "8888"},
    {"kubeflow", "8080"},
    {"mlflow", "5000"},
    {"mpi", "6551"},
    {"nifi", "8080"},
    {"openmpi", "6551"},
    {"ray", "8265"},
    {"rstudio", "8787"},
    {"rstudio-server", "8787"},
    {"sagemaker", "443"},
    {"singularity", "11371"},
    {"slurm", "6817"},
    {"spark", "7077"},
    {"spark-master", "7077"},
    {"spark-worker", "8081"},
    {"tensorflow", "6006"},
    {"torch", "6006"},
    {"yarn", "8050"},

    // DNS and service discovery
    {"bonjour", "5353"},
    {"dns", "53"},
    {"llmnr", "5355"},
    {"mdns", "5353"},
    {"netbios", "137"},
    {"netbios-dgm", "138"},
    {"netbios-ssn", "139"},
    {"ssdp", "1900"},
    {"upnp", "1900"},
    {"zeroconf", "5353"},
    {"zookeeper", "2181"},
    {"zookeeper-admin", "8080"},

    // Web server interface protocols
    {"ajp", "8009"},
    {"cgi", "80"},
    {"fcgi", "9000"},
    {"icap", "1344"},
    {"scgi", "4000"},
    {"uwsgi", "3031"},

    // Printing and scanning
    {"cpd", "9102"},
    {"cups", "631"},
    {"cups-ipp", "631"},
    {"epsontm", "9100"},
    {"hplip", "1782"},
    {"pjl", "9100"},
    {"printer", "515"},
    {"scanner", "6566"},
    {"twain", "9877"},

    // Terminals and remote access
    {"rdp", "3389"},
    {"rlogin", "513"},
    {"rsh", "514"},
    {"telnet", "23"},
    {"vnc", "5900"},
    {"rexec", "512"},
    {"rwhod", "513"},
    {"supdup", "95"},
    {"tn3270", "23"},
    {"x11", "6000"},
    {"xdmcp", "177"},

    // Historical or specialized services and protocols
    {"afs", "7000"},
    {"appletalk", "0"},
    {"archie", "1525"},
    {"bgmp", "264"},
    {"bgp", "179"},
    {"cat", "20986"},
    {"chargen", "19"},
    {"daytime", "13"},
    {"decnet", "0"},
    {"discard", "9"},
    {"echo", "7"},
    {"finger", "79"},
    {"gnutella", "6346"},
    {"gopher", "70"},
    {"icb", "7326"},
    {"ipmi", "623"},
    {"ipx", "0"},
    {"irc", "6667"},
    {"ircs", "6697"},
    {"jabber", "5222"},
    {"memoq", "2705"},
    {"minecraft", "25565"},
    {"nntps", "563"},
    {"ntp", "123"},
    {"openvpn", "1194"},
    {"prospero", "1525"},
    {"proxy", "1080"},
    {"qotd", "17"},
    {"quake", "26000"},
    {"rpc", "111"},
    {"rtcp", "5005"},
    {"rtp", "5004"},
    {"rtsp", "554"},
    {"rstp", "554"},
    {"snmp", "161"},
    {"snmptrap", "162"},
    {"socks", "1080"},
    {"socks5", "1080"},
    {"stun", "3478"},
    {"talk", "517"},
    {"teamspeak", "9987"},
    {"tftp", "69"},
    {"time", "37"},
    {"trados", "53800"},
    {"turn", "3478"},
    {"turns", "5349"},
    {"uucp", "540"},
    {"vmtp", "1000"},
    {"wais", "210"},
    {"whois", "43"},
    {"wireguard", "51820"},
    {"x25", "1998"},
    {"xliff", "80"},
    {"xmpp", "5222"},
    {"xmpps", "5223"},
    {"z39.50", "210"}
};

// default_ports as the library holds it: its lines one after the other in one array of characters, each the size of the
// scheme, the size of the port, the scheme, the port and a NUL. No pointer: the loader of a shared library or of a
// position-independent program would write each one, two a line, before main (qb-io-test-unit-uri-tables).
constexpr std::size_t default_port_text_size = []() consteval {
    std::size_t size = 0;
    for (auto const &[name, port] : default_ports)
        size += 2 + name.size() + port.size() + 1;
    return size;
}();
constexpr auto default_port_text = []() consteval {
    std::array<char, default_port_text_size> text{};
    auto                                     at = text.begin();
    for (auto const &[name, port] : default_ports) {
        *at++ = static_cast<char>(name.size());
        *at++ = static_cast<char>(port.size());
        at    = std::copy(name.begin(), name.end(), at);
        at    = std::copy(port.begin(), port.end(), at) + 1;
    }
    return text;
}();

// The longest scheme of default_ports: a longer one is not looked up.
constexpr std::size_t default_port_max_scheme_size = []() consteval {
    std::size_t max_size = 0;
    for (auto const &entry : default_ports)
        max_size = std::max(max_size, entry.first.size());
    return max_size;
}();

// The bit that is clear in the upper case letters alone, of the octets a scheme holds: letters, digits, '+', '-' and '.'
// (is_scheme_character()). Set in an octet of a scheme, it gives the octet in lower case.
constexpr std::uint8_t lower_case_bit = 0x20;

// Where the search for a scheme begins in default_port_index: from its size and its first, middle and last octets,
// whatever their case. The factors were searched for: nine schemes of the table in ten are in that slot, and none is
// past the fourth.
constexpr std::size_t default_port_slots = 2048;

constexpr std::size_t
default_port_slot(std::string_view scheme) noexcept {
    const auto octet = [scheme](std::size_t at) noexcept {
        return static_cast<std::size_t>(static_cast<std::uint8_t>(scheme[at]) | lower_case_bit);
    };
    const std::size_t size = scheme.size();
    return (octet(0) * 1893 + octet(size / 2) * 1907 + octet(size - 1) * 95 + size * 109) % default_port_slots;
}

// Where each scheme begins in default_port_text, in the first slot that was free from its default_port_slot() on; 0 in a
// free slot, where the search for a scheme ends: there is one.
static_assert(std::size(default_ports) < default_port_slots && default_port_text_size <= std::numeric_limits<std::uint16_t>::max());
constexpr auto default_port_index = []() consteval {
    std::array<std::uint16_t, default_port_slots> index{};
    std::size_t                                   at = 0;
    for (auto const &[name, port] : default_ports) {
        std::size_t slot = default_port_slot(name);
        while (index[slot])
            slot = (slot + 1) % default_port_slots;
        index[slot] = static_cast<std::uint16_t>(at += 2);
        at += name.size() + port.size() + 1;
    }
    return index;
}();

// The scheme that begins at `at` in default_port_text, and the port that follows a scheme there.
constexpr std::string_view
default_port_scheme(std::size_t at) noexcept {
    return {default_port_text.data() + at, static_cast<std::size_t>(default_port_text[at - 2])};
}
constexpr std::string_view
default_port_after(std::string_view scheme) noexcept {
    return {scheme.data() + scheme.size(), static_cast<std::size_t>(scheme.data()[-1])};
}

// The lookup compares two octets at least, and reads a scheme in lower case: a line it could not reach, or whose name is
// shorter than what it compares, does not compile. A line is a scheme (is_valid_scheme()) of two octets or more, without
// an upper case letter, and the first one its own search meets.
constexpr bool every_default_port_is_found = []() consteval {
    std::size_t at = 0;
    for (auto const &[name, port] : default_ports) {
        auto const letter = [](char c) {
            return c >= 'a' && c <= 'z';
        };
        if (name.size() < sizeof(std::uint16_t) || !letter(name.front()))
            return false;
        for (char const c : name)
            if (!letter(c) && !(c >= '0' && c <= '9') && c != '+' && c != '-' && c != '.')
                return false;
        std::size_t slot = default_port_slot(name);
        while (default_port_scheme(default_port_index[slot]) != name)
            slot = (slot + 1) % default_port_slots;
        if (default_port_index[slot] != (at += 2) || default_port_after(default_port_scheme(at)) != port)
            return false;
        at += name.size() + port.size() + 1;
    }
    return true;
}();
static_assert(every_default_port_is_found);

// True when `scheme`, in lower case, is `name`; both hold `size` octets, a Word or more. A Word at a time, then the last.
template <typename Word>
inline bool
same_scheme(const char *name, const char *scheme, std::size_t size) noexcept {
    const auto same_at = [name, scheme](std::size_t at) noexcept {
        Word known, read;
        std::memcpy(&known, name + at, sizeof(Word));
        std::memcpy(&read, scheme + at, sizeof(Word));
        constexpr auto lower_case_bits = static_cast<Word>(std::numeric_limits<Word>::max() / 0xFF * lower_case_bit);
        return known == static_cast<Word>(read | lower_case_bits);
    };
    for (std::size_t at = 0; at + sizeof(Word) < size; at += sizeof(Word))
        if (!same_at(at))
            return false;
    return same_at(size - sizeof(Word));
}

// The default port of a scheme that is not empty, whatever its case (RFC 3986 §3.1): a view of default_port_text, or an empty
// one for a scheme it does not hold. Out of line: a text that names its port, or has no scheme, does not pay for it.
static QB_NOINLINE std::string_view
default_port(std::string_view scheme) noexcept {
    const std::size_t size = scheme.size();
    if (size > default_port_max_scheme_size)
        return {};
    std::size_t slot = default_port_slot(scheme);
    while (const std::size_t at = default_port_index[slot]) {
        const std::string_view name = default_port_scheme(at);
        if (name.size() == size
            && (size >= 8   ? same_scheme<std::uint64_t>(name.data(), scheme.data(), size)
                : size >= 4 ? same_scheme<std::uint32_t>(name.data(), scheme.data(), size)
                            : same_scheme<std::uint16_t>(name.data(), scheme.data(), size)))
            return default_port_after(name);
        slot = (slot + 1) % default_port_slots;
    }
    return {};
}

// Helper function to check if a character is a digit
inline bool
is_digit(char c) {
    return c >= '0' && c <= '9';
}

// What encode(std::string_view) writes for an octet it keeps as one octet, and 0 for an octet it writes as "%XX", one
// lookup an octet (Huly QB-1248): an unreserved octet (is_unreserved()) is itself, a space is '+'. unit/core/uri-parse
// holds encode() to that rule for each of the 256 octets, and decode() -- which reads its digits in `tbl` -- for every
// pair of octets after a '%'.
constexpr auto encoded_octet = [] {
    std::array<char, 256> table{};
    for (unsigned char const c : std::string_view{"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-._~"})
        table[c] = static_cast<char>(c);
    table[static_cast<unsigned char>(' ')] = '+';
    return table;
}();

// The bytes a path holds as themselves, one lookup a byte (Huly QB-1187): [0] a URI reference's, is_path_character();
// [1] a request target's, is_request_path_character(). unit/core/uri-parse holds both readings to those predicates for
// every byte.
constexpr auto path_octet = [] {
    std::array<std::array<bool, 256>, 2> table{};
    for (unsigned char const c : std::string_view{"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-._~!$&'()*+,;=%/:@"})
        table[0][c] = table[1][c] = true;
    for (unsigned char const c : std::string_view{"[]|"})
        table[1][c] = true;
    return table;
}();

// What each octet is to an authority, one lookup an octet: 0 where is_authority_character() refuses it, else
// `held_by_authority`, with the bit of the search that octet makes necessary -- of the '@' that ends a user info, or of a port
// (':') and the brackets around an IP literal ('['). unit/core/uri-parse holds it to that predicate for every octet.
constexpr std::uint8_t held_by_authority = 1, asks_for_user_info = 2, asks_for_port = 4;

constexpr auto authority_octet = [] {
    std::array<std::uint8_t, 256> table{};
    for (unsigned char const c : std::string_view{"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-._~!$&'()*+,;=%@:[]"})
        table[c] = held_by_authority;
    table['@'] |= asks_for_user_info;
    table[':'] |= asks_for_port;
    table['['] |= asks_for_port;
    return table;
}();

// Extract a substring between two pointers as std::string_view
inline std::string_view
make_string_view(const char *begin, const char *end) {
    if (!begin || !end || begin > end)
        return {};
    return {begin, static_cast<std::size_t>(end - begin)};
}

// A view of `from`'s text, re-pointed at the same offset of `to`'s; a view of anything else -- the static "/" of a
// path-less uri, a default port from the scheme table -- or an unset one is kept as it is. The bounds are compared as
// integers: comparing pointers into unrelated objects is unspecified.
inline std::string_view
rebase_view(std::string_view view, const char *from, std::size_t from_size, const char *to) noexcept {
    const auto at    = reinterpret_cast<std::uintptr_t>(view.data());
    const auto first = reinterpret_cast<std::uintptr_t>(from);
    if (!view.data() || at < first || at + view.size() > first + from_size)
        return view;
    return {to + (at - first), view.size()};
}

// Copies and moves carry the value as it is -- the parsed components, the validity, the family and the query map,
// edits included -- with every view re-pointed at this object's text (Huly QB-351). They used to re-parse the source
// text: every edit made through queries() was lost, and the copy paid a whole parse.
void
uri::adopt_views(uri const &rhs, const char *rhs_text, std::size_t rhs_size) noexcept {
    const char *const text = _source.data();
    _af                    = rhs._af;
    _valid                 = rhs._valid;
    _scheme                = rebase_view(rhs._scheme, rhs_text, rhs_size, text);
    _user_info             = rebase_view(rhs._user_info, rhs_text, rhs_size, text);
    _host                  = rebase_view(rhs._host, rhs_text, rhs_size, text);
    _port                  = rebase_view(rhs._port, rhs_text, rhs_size, text);
    _path                  = rebase_view(rhs._path, rhs_text, rhs_size, text);
    _raw_queries           = rebase_view(rhs._raw_queries, rhs_text, rhs_size, text);
    _fragment              = rebase_view(rhs._fragment, rhs_text, rhs_size, text);
}

// Constructor/Destructor implementations
uri::uri(uri &&rhs) noexcept {
    *this = std::move(rhs);
}

uri::uri(uri const &rhs)
    : _source(rhs._source)
    , _queries(rhs._queries) {
    adopt_views(rhs, rhs._source.data(), rhs._source.size());
}

uri::uri(std::string const &str, int af)
    : _af(af)
    , _source(str) {
    parse();
}

uri::uri(std::string &&str, int af) noexcept
    : _af(af)
    , _source(std::move(str)) {
    parse();
}

// Enhanced parsing implementation. Each reading is a function of its own: a reference does not pay for the tests of the others.
template <uri::reading how>
bool
uri::parse() noexcept {
    _valid       = true;
    _scheme      = {};
    _user_info   = {};
    _host        = {};
    _port        = {};
    _path        = {};
    _raw_queries = {};
    _fragment    = {};
    _queries.clear();

    // An origin-form target is an absolute path: it begins with '/'. An authority-form one is a host and a port, an
    // absolute-form one a scheme and an authority: no request target is empty. Only a reference and an absolute-form
    // target are read for a scheme.
    if constexpr (how != reading::reference) {
        bool refused = _source.empty();
        if constexpr (how == reading::origin_form)
            refused = refused || _source.front() != '/';
        if (refused) {
            _valid = false;
            return false;
        }
    }

    if (_source.empty()) {
        _path = "/";
        return true;
    }

    const char *p     = _source.c_str();
    const char *p_end = p + _source.length();

    // Storage for component pointers
    const char *scheme_begin   = nullptr;
    const char *scheme_end     = nullptr;
    const char *uinfo_begin    = nullptr;
    const char *uinfo_end      = nullptr;
    const char *host_begin     = nullptr;
    const char *host_end       = nullptr;
    const char *port_begin     = nullptr;
    const char *port_end       = nullptr;
    const char *path_begin     = nullptr;
    const char *path_end       = nullptr;
    const char *query_begin    = nullptr;
    const char *query_end      = nullptr;
    const char *fragment_begin = nullptr;
    const char *fragment_end   = nullptr;

    // Determine if this is an absolute URI or a relative reference
    // by looking for a scheme (which must be followed by a colon)
    const char *p2 = p;

    // Scheme must start with a letter
    // Cast to unsigned char: passing a negative `char` (a non-ASCII byte) to
    // isalpha() is UB per the C standard.
    constexpr bool uri_reading = how == reading::reference || how == reading::absolute_form;
    if constexpr (uri_reading) {
        if (isalpha(static_cast<unsigned char>(*p2))) {
            // Check for valid scheme characters (a-z, A-Z, 0-9, +, -, .)
            const char *potential_scheme_end = p2 + 1;
            while (potential_scheme_end < p_end && is_scheme_character(*potential_scheme_end)) {
                potential_scheme_end++;
            }

            // If we found a colon after valid scheme chars, we have a scheme
            if (potential_scheme_end < p_end && *potential_scheme_end == ':') {
                scheme_begin = p;
                scheme_end   = potential_scheme_end;
                p            = potential_scheme_end + 1; // Move past colon
            }
        }
    }

    // Check for authority (//...). An origin-form target has none: its `//` begins a path whose first segment is
    // empty (RFC 9112 §3.2.1 absolute-path), which a reference reads as a network-path (RFC 3986 §4.2). An
    // authority-form target is one, without the `//`. An absolute-form target is a scheme, then one.
    const char    *authority_begin = nullptr;
    const char    *authority_end   = nullptr;
    constexpr bool authority_form  = how == reading::authority_form;

    if constexpr (how == reading::absolute_form) {
        if (!scheme_begin || p + 1 >= p_end || p[0] != '/' || p[1] != '/') {
            _valid = false;
            return false;
        }
    }

    bool has_authority = authority_form;
    if constexpr (uri_reading)
        has_authority = p + 1 < p_end && p[0] == '/' && p[1] == '/';
    if (has_authority) {
        if constexpr (!authority_form)
            p += 2; // Skip "//"
        authority_begin = p;

        // Authority continues until '/', '?', '#', or end of string. `held` keeps what its octets ask for: a host alone is
        // read once.
        std::uint8_t held = 0;
        for (std::uint8_t octet; p < p_end && (octet = authority_octet[static_cast<unsigned char>(*p)]) != 0; p++)
            held |= octet;
        if (p < p_end && *p != '/' && *p != '?' && *p != '#') {
            _valid = false;
            return false; // Invalid authority character
        }
        authority_end = p;

        // If we have an authority, break it into components
        if (authority_begin < authority_end) {
            // Scan for user info (ends with @)
            const char *at_sign = nullptr;
            if (held & asks_for_user_info) {
                for (at_sign = authority_begin; *at_sign != '@';)
                    ++at_sign;
            }

            if (at_sign) {
                uinfo_begin = authority_begin;
                uinfo_end   = at_sign;
                host_begin  = at_sign + 1;
            } else {
                host_begin = authority_begin;
            }

            // Now find the port if it exists (preceded by :)
            // Start from the end of the authority and scan backwards
            const char *colon = nullptr;

            if (!(held & asks_for_port)) {
                host_end = authority_end;
            } else if (host_begin < authority_end && *host_begin == '[') {
                // Handle IPv6 addresses [...]
                const char *ipv6_end = nullptr;

                // Find matching ']'
                for (const char *h = host_begin + 1; h < authority_end; h++) {
                    if (*h == ']') {
                        ipv6_end = h;
                        break;
                    }
                }

                if (!ipv6_end) {
                    _valid = false;
                    return false; // Unclosed IPv6 bracket
                }

                // The closing bracket ends the host, and the authority holds nothing after it but ":" port
                // (RFC 3986 3.2.2): any other suffix is rejected, never dropped (Huly QB-352).
                host_end = ipv6_end + 1; // Include closing bracket
                if (host_end < authority_end) {
                    if (*host_end != ':') {
                        _valid = false;
                        return false; // Text after the bracket that is not a port
                    }
                    port_begin = host_end + 1; // Skip the colon; an empty port is the scheme's default
                    port_end   = authority_end;

                    // Validate port (must be all digits)
                    for (const char *digit = port_begin; digit < port_end; digit++) {
                        if (!is_digit(*digit)) {
                            _valid = false;
                            return false; // Invalid port
                        }
                    }
                }
            } else {
                // A reg-name or an IPv4 host, possibly empty (RFC 3986 3.2.2): its port's colon may be its first byte
                for (const char *h = authority_end; h != host_begin;) {
                    if (*--h == ':') {
                        // Found potential port separator
                        colon = h;

                        // Verify all characters after colon are digits
                        bool all_digits = true;
                        for (const char *digit = colon + 1; digit < authority_end; digit++) {
                            if (!is_digit(*digit)) {
                                all_digits = false;
                                break;
                            }
                        }

                        // An empty port ("host:") is the scheme's default (RFC 3986 3.2.3) unless the colon belongs to
                        // an unbracketed IPv6 host ("fe80::"), whose colons stay in the host; looked for only then.
                        const bool empty_port = colon + 1 == authority_end;
                        const bool bare_ipv6  = empty_port && std::find(host_begin, colon, ':') != colon;
                        if (all_digits && !bare_ipv6) {
                            host_end   = colon;
                            port_begin = colon + 1;
                            port_end   = authority_end;
                        } else {
                            // Not a valid port, treat as part of hostname
                            host_end = authority_end;
                        }
                        break;
                    }
                }

                // No port found
                if (!colon) {
                    host_end = authority_end;
                }
            }
        }
    }

    // An authority-form target is `uri-host ":" port` and nothing else (RFC 9112 §3.2.3): no userinfo, a host
    // (an IP literal holds more than its brackets, a reg-name or an IPv4 address no ':'), a port, and no path,
    // query or fragment after them.
    if constexpr (authority_form) {
        const bool bracketed  = host_begin && host_begin < host_end && *host_begin == '[';
        const bool no_host    = !host_begin || host_end - host_begin <= (bracketed ? 2 : 0);
        const bool bare_colon = !no_host && !bracketed && std::find(host_begin, host_end, ':') != host_end;
        if (p != p_end || uinfo_begin || no_host || bare_colon || !port_begin || port_begin == port_end) {
            _valid = false;
            return false;
        }
    }

    // Parse path - it's everything from current position until a '?' or '#'. The path of a request target a server
    // received may also hold the octets a browser sends unencoded (is_request_path_character(), Huly QB-1187); a
    // reference's may not, so that a URI a client builds keeps its meaning.
    if (p < p_end) {
        path_begin = p;

        auto const &allowed = path_octet[how != reading::reference];
        while (p < p_end && *p != '?' && *p != '#') {
            if (!allowed[static_cast<unsigned char>(*p)]) {
                _valid = false;
                return false; // Invalid path character
            }
            p++;
        }

        path_end = p;
    }

    // Parse query
    if (p < p_end && *p == '?') {
        p++; // Skip '?'
        query_begin = p;
#if defined(__GNUC__) && !defined(__clang__)
        // GCC keeps the no-query path lean when presence is recorded here and only
        // nonempty contents reach the decoding block. Other compilers retain its original shape.
        _raw_queries = std::string_view{query_begin, 0};
#endif

        // For query, we're more lenient - accept all characters except '#'
        while (p < p_end && *p != '#') {
            p++;
        }

        query_end = p;
    }

    // Parse fragment
    if (p < p_end && *p == '#') {
        p++; // Skip '#'
        fragment_begin = p;

        // For fragment, accept all remaining characters
        fragment_end = p_end;
    }

    // Store the extracted components
    if (scheme_begin) {
        _scheme = make_string_view(scheme_begin, scheme_end);
        if (_scheme == "unix") {
            _af = AF_UNIX;
        }
    }

    if (uinfo_begin) {
        _user_info = make_string_view(uinfo_begin, uinfo_end);
    }

    if (host_begin) {
        _host = make_string_view(host_begin, host_end);

        // Determine address family if not unix
        if (_af != AF_UNIX) {
            // If we have square brackets, it's IPv6
            if (_host.size() >= 2 && _host.front() == '[' && _host.back() == ']') {
                _af = AF_INET6;
                // Strip the brackets for cleaner host access
                _host = make_string_view(host_begin + 1, host_end - 1);
            } else {
                // Check if it contains colons (IPv6) or is pure IPv4
                _af = _host.find(':') != std::string::npos ? AF_INET6 : AF_INET;
            }
        }
    }

    if (port_begin && port_begin < port_end) {
        _port = make_string_view(port_begin, port_end);
    } else if (!_scheme.empty()) {
        // The scheme is handed over as its two words, each read alone. Copied as one object, MSVC reads the view in one
        // 16-byte load, which a text without a host ("https://", "unix:///run/x") wrote just before in two 8-byte
        // stores: no store can serve that load, and it waits for both to reach the cache -- 10 of the 32 ns that
        // "https://" took to parse (Huly QB-1453).
        _port = default_port({_scheme.data(), _scheme.size()});
    }

    // Always ensure path has a value - default is "/"
    if (path_begin && path_begin < path_end) {
        _path = make_string_view(path_begin, path_end);
    } else {
        _path = "/";
    }

    if (query_begin
#if defined(__GNUC__) && !defined(__clang__)
        && query_begin < query_end
#endif
    ) {
        // Store raw query string
        _raw_queries = make_string_view(query_begin, query_end);

        // Parse query parameters: the one part of a parse that allocates
        if (!read_query_parameters(query_begin, query_end)) [[unlikely]]
            return reset_invalid(); // the query map could not be allocated: a failed parse (Huly QB-1248)
    }

    if (fragment_begin) {
        _fragment = std::string_view(fragment_begin, static_cast<std::size_t>(fragment_end - fragment_begin));
    }

    return true;
}

// parse_query_parameters() for parse(), which is noexcept: the query map is all a parse allocates (its buckets, a node
// and a vector a key, a key or a value decoded past the small-string buffer), so the handler of that failure is here,
// around the one call that throws, and out of line. As a function-try-block around parse() it put the whole scan of the
// text in a try region, which MSVC compiles with other registers and another block order -- 2 to 3 % of a parse (Huly
// QB-1248). Neither function is inlined into its caller: the scan stays out of every try region.
QB_NOINLINE bool
uri::read_query_parameters(const char *begin, const char *end) noexcept try {
    parse_query_parameters(begin, end);
    return true;
} catch (...) {
    return false;
}

// Improved query parameter parsing to handle complex cases
QB_NOINLINE void
uri::parse_query_parameters(const char *begin, const char *end) {
    if (begin >= end)
        return;

    const char *param_start = begin;

    while (param_start < end) {
        // Skip consecutive ampersands (e.g., "?&&&key=value")
        while (param_start < end && *param_start == '&') {
            param_start++;
        }

        if (param_start >= end)
            break;

        // Find key-value separator (=) and parameter end (&)
        const char *equals    = nullptr;
        const char *param_end = nullptr;

        for (const char *p = param_start; p < end; p++) {
            if (*p == '=' && !equals) {
                equals = p;
            } else if (*p == '&') {
                param_end = p;
                break;
            }
        }

        if (!param_end) {
            param_end = end;
        }

        // The key is what precedes the first '=' -- the whole parameter when there is none -- and the value what follows
        // it, empty when nothing does. Each is decoded into the string it stays in: assigned from a temporary, it was
        // built in one object and moved into another right behind the stores of its octets (Huly QB-1248).
        const char *const key_end = equals ? equals : param_end;
        std::string       key     = decode(std::string_view(param_start, static_cast<std::size_t>(key_end - param_start)));
        std::string       value   = equals && equals + 1 < param_end
                                        ? decode(std::string_view(equals + 1, static_cast<std::size_t>(param_end - (equals + 1))))
                                        : std::string();

        // Store in our map
        _queries[std::move(key)].push_back(std::move(value)); // folded in place: no copy of a long key

        // Move to next parameter
        param_start = param_end + 1;
    }
}

std::string
uri::decode(std::string_view input) {
    // A decoded text is never longer than its source, so the result is sized once, written through a pointer and cut
    // to what was written: one allocation, as before, and no capacity test, length store and terminator an octet, which
    // is what a push_back() costs (Huly QB-1248). Nothing in the loop can throw: its code is the same in a function
    // that is noexcept and in one that is not. Every return names the one object, so every compiler builds the result
    // in the caller's; an empty source leaves before the loop, which is then entered with an octet to read -- what
    // g++'s unroller needs to know to unroll it.
    std::string result(input.size(), '\0');
    if (input.empty())
        return result;

    char             *out = result.data();
    const char       *in  = input.data();
    const char *const end = in + input.size();

    while (in != end) {
        const char c = *in++;
        if (c == '%') {
            // "%XX" is the octet its two hexadecimal digits name -- `tbl` holds a digit's value and -1 for any other
            // octet, so both are digits when neither value has its sign set; any other '%' stands for itself
            if (end - in >= 2) {
                const int high = tbl[static_cast<unsigned char>(in[0])];
                const int low  = tbl[static_cast<unsigned char>(in[1])];
                if ((high | low) >= 0) {
                    *out++ = static_cast<char>((high << 4) | low);
                    in += 2;
                    continue;
                }
            }
            *out++ = '%';
        } else {
            *out++ = c == '+' ? ' ' : c; // application/x-www-form-urlencoded: '+' is a space
        }
    }

    // Cut to what was written -- shorter by two octets an escape, so nothing is allocated; a text with no escape is
    // returned as it was sized
    if (const auto written = static_cast<std::size_t>(out - result.data()); written != input.size())
        result.resize(written);
    return result;
}

std::string
uri::encode(std::string_view input) {
    // Two passes and one allocation of the exact size (Huly QB-1248): an octet is written as one (`encoded_octet`:
    // an unreserved octet as itself, a space as '+') or as the three of "%XX". The result used to be reserved at three
    // times its source and kept that capacity, and each octet went through a push_back(). One return, as decode().
    std::size_t escaped = 0;
    for (const char ch : input)
        escaped += encoded_octet[static_cast<unsigned char>(ch)] == 0;

    std::string encoded(input.size() + 2 * escaped, '\0');
    char       *out = encoded.data();
    for (const char ch : input) {
        const auto c = static_cast<unsigned char>(ch);
        if (const char one = encoded_octet[c]) {
            *out++ = one;
        } else {
            *out++ = '%';
            *out++ = hex[c >> 4];
            *out++ = hex[c & 0xF];
        }
    }

    return encoded;
}

std::string
uri::decode(const char *input, std::size_t size) {
    if (!input || size == 0)
        return {};

    return decode(std::string_view(input, size));
}

std::string
uri::encode(const char *input, std::size_t size) {
    if (!input || size == 0)
        return {};

    return encode(std::string_view(input, size));
}

// Factory method
uri
uri::parse(std::string const &str, int af) noexcept try {
    return {str, af};
} catch (...) {
    uri invalid; // the copy of the text could not be allocated (Huly QB-1248)
    invalid.reset_invalid();
    return invalid;
}

uri
uri::origin_form(std::string target) noexcept {
    uri result;
    result._source = std::move(target);
    result.parse<reading::origin_form>();
    return result;
}

uri
uri::absolute_form(std::string target) noexcept {
    uri result;
    result._source = std::move(target);
    result.parse<reading::absolute_form>();
    return result;
}

uri
uri::authority_form(std::string target) noexcept {
    uri result;
    result._source = std::move(target);
    result.parse<reading::authority_form>();
    return result;
}

// The in-place readers: the shape of operator=(std::string const &) with the reading passed through. The family is
// reset as from() resets it (Huly QB-350); the text is copied into the source the uri already owns, and parse() clears
// the query map without freeing its storage.
bool
uri::read_origin_form(std::string_view target) noexcept try {
    _af = AF_INET;
    _source.assign(target);
    return parse<reading::origin_form>();
} catch (...) {
    return reset_invalid(); // the copy of the text could not be allocated (Huly QB-1248)
}

bool
uri::read_absolute_form(std::string_view target) noexcept try {
    _af = AF_INET;
    _source.assign(target);
    return parse<reading::absolute_form>();
} catch (...) {
    return reset_invalid(); // the copy of the text could not be allocated (Huly QB-1248)
}

bool
uri::read_authority_form(std::string_view target) noexcept try {
    _af = AF_INET;
    _source.assign(target);
    return parse<reading::authority_form>();
} catch (...) {
    return reset_invalid(); // the copy of the text could not be allocated (Huly QB-1248)
}

// Assignment operators
uri &
uri::operator=(std::string const &str) {
    from(str);
    return *this;
}

uri &
uri::operator=(std::string &&str) noexcept {
    from(std::move(str));
    return *this;
}

uri &
uri::operator=(uri const &rhs) {
    if (this != &rhs)
        *this = uri(rhs); // copy, then the noexcept move: an allocation failure leaves *this as it was
    return *this;
}

uri &
uri::operator=(uri &&rhs) noexcept {
    if (this == &rhs)
        return *this;
    // The text's address before the move: a short text lives in std::string's own buffer, which a move COPIES, so the
    // views are re-pointed from where the text was to where it is now.
    const char *const rhs_text = rhs._source.data();
    const std::size_t rhs_size = rhs._source.size();
    _source                    = std::move(rhs._source);
    _queries                   = std::move(rhs._queries);
    adopt_views(rhs, rhs_text, rhs_size);
    // The moved-from uri is a default-constructed one: none of its views may name the text it gave away.
    rhs._source.clear();
    rhs._queries.clear();
    rhs._af     = AF_INET;
    rhs._valid  = true;
    rhs._scheme = rhs._user_info = rhs._host = rhs._port = rhs._path = rhs._raw_queries = rhs._fragment = {};
    return *this;
}

// Utility methods
// A new text is classified from AF_INET, the family a uri constructed from it starts from -- never from the family
// the previous text left: parse() reads `_af` to know whether the text already said AF_UNIX, so a uri that once held
// `unix://...` stayed AF_UNIX through `u = "tcp://127.0.0.1:80"` (Huly QB-350).
bool
uri::from(std::string const &rhs) {
    _source = rhs; // first: a copy that throws leaves the uri as it was (Huly QB-1248)
    _af     = AF_INET;
    return parse();
}

bool
uri::from(std::string &&rhs) noexcept {
    _af     = AF_INET;
    _source = std::move(rhs);
    return parse();
}

// Helpers for parsing/constructing URIs
bool
uri::is_valid_scheme(std::string_view scheme) noexcept {
    if (scheme.empty() || !isalpha(static_cast<unsigned char>(scheme[0])))
        return false;

    for (char c : scheme) {
        if (!is_scheme_character(c))
            return false;
    }

    return true;
}

bool
uri::is_valid_host(std::string_view host) noexcept {
    if (host.empty())
        return false;

    // Check if IPv6 format
    if (host.size() >= 2 && host[0] == '[' && host.back() == ']') {
        // Would add IPv6 validation logic here
    }

    // For regular hostname or IPv4, validate each character
    for (char c : host) {
        if (!is_authority_character(c))
            return false;
    }

    return true;
}

// Improved path normalization. A backslash separates segments as a forward slash does, and is read where it stands: the
// path is written once, with its result, so a result that cannot be allocated leaves it as it was (Huly QB-1248).
bool
uri::normalize_path(std::string &path) noexcept try {
    if (path.empty()) {
        path = "/";
        return true;
    }

    // Optimize for simple cases
    if (path == "/" || path == "\\" || path == ".") {
        path = "/";
        return true;
    }

    // Handle relative vs absolute paths
    bool is_absolute = path[0] == '/' || path[0] == '\\';

    // Split the path into segments, at a forward slash or a backslash. The next of each is searched alone, by the
    // library's search for one octet, and searched again only once it is passed: the path is read once for each. The
    // library's search for the next of the two (find_first_of) is prepared again for each segment, a few octets long --
    // a table of 256 octets cleared or a vector routine called by MSVC's -- and libstdc++'s tests the pair octet by
    // octet, twice the instructions of v3.3.0 on segments of 400 octets (Huly QB-1453). A segment is built in its place
    // in the vector: built apart, it is moved there, a call of std::string's move constructor under g++-14, whose
    // inlining budget for this unit is spent before it gets here.
    std::vector<std::string> segments;
    size_t                   start     = is_absolute ? 1 : 0;
    size_t                   slash     = path.find('/', start);
    size_t                   backslash = path.find('\\', start);

    for (size_t pos; (pos = std::min(slash, backslash)) != std::string::npos; start = pos + 1) {
        if (pos > start) {
            segments.emplace_back(path, start, pos - start);
        }
        if (pos == slash)
            slash = path.find('/', pos + 1);
        else
            backslash = path.find('\\', pos + 1);
    }

    // Add the last segment if it exists
    if (start < path.size()) {
        segments.emplace_back(path, start);
    }

    // Process "." and ".." segments. No more are kept than were read, and room for all of them is taken once: a vector
    // that grows moves every string it holds, at each step.
    std::vector<std::string> normalized;
    normalized.reserve(segments.size());
    for (const auto &segment : segments) {
        if (segment == ".") {
            // Skip current directory
        } else if (segment == "..") {
            if (!normalized.empty() && normalized.back() != "..") {
                normalized.pop_back(); // Go up one directory
            } else if (!is_absolute) {
                normalized.push_back(".."); // For relative paths, keep .. segments
            }
            // For absolute paths, ignore .. at root
        } else {
            normalized.push_back(segment);
        }
    }

    // Rebuild the path
    std::string result;

    if (is_absolute) {
        result = "/";
    }

    for (std::size_t i = 0; i < normalized.size(); ++i) {
        result += normalized[i];
        if (i < normalized.size() - 1) {
            result += "/";
        }
    }

    // Handle empty paths after normalization
    if (result.empty() && is_absolute) {
        result = "/";
    }

    path = std::move(result);
    return true;
} catch (...) {
    return false; // the result could not be allocated: the path is as it was (Huly QB-1248)
}

// What a read or a parse that cannot allocate leaves (Huly QB-1248): a default-constructed uri that is not valid. The
// text and the query map keep their storage, which the next read reuses.
bool
uri::reset_invalid() noexcept {
    _af    = AF_INET;
    _valid = false;
    _source.clear();
    _queries.clear();
    _scheme = _user_info = _host = _port = _path = _raw_queries = _fragment = {};
    return false;
}

} // namespace qb::io
