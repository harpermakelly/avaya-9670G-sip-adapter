// simphone: a simulated Avaya 9670G for testing the adapter. See ../README.md.
//
// It logs in like the phone (RAS), waits for the adapter to open the signalling connection, and then sends and understands
// Avaya's button and display messages (CCMS) over it. Sound is a G.711 test tone, sent and measured but not played.

#include <ptlib.h>
#include <ptlib/pprocess.h>
#include <h225.h>
#include <h245.h>
#include <q931.h>
#include <h323pdu.h>
#include <h235/h235crypto.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <openssl/evp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#include <string>
#include <vector>

typedef std::vector<BYTE> Bytes;

static const char * const ProtocolId = "0.0.8.2250.0.4";
static const char * const AvayaRas = "2.16.840.1.113778.4.2.1";		// Avaya's extra data in a login
static const char * const AvayaCcms = "2.16.840.1.113778.4.2.10";	// buttons, lights and display
static const char * const DesEcb = "1.3.14.3.2.6";
static const char * const DesCts = "2.16.840.1.114187.1.3";
static const int RasPort = 49300, SignalPort = 1720, RtpPort = 2050;

class SimPhone : public PProcess
{
	PCLASSINFO(SimPhone, PProcess)
public:
	SimPhone();
	void Main();

private:
	// login
	bool Login();
	void SendRas(H225_RasMessage & msg);
	bool ReceiveRas(H225_RasMessage & msg);
	void SetLoginToken(H225_RegistrationRequest & rrq, const H235_ClearToken & challenge);
	void WaitForSwitch();
	void SendSetup();

	// signalling
	void SendQ931(Q931 & q931, H225_H323_UserInformation & uuie);
	void SendCcms(const Bytes & message);
	void OnQ931(const PBYTEArray & pdu);
	void OnFastStart(const H225_ArrayOf_PASN_OctetString & fastStart);
	void OnCcms(const Bytes & message);
	void OnDisplay(const Bytes & group);

	// what a person does
	void Handset(bool up);
	void Key(char key);
	void Button(BYTE group, BYTE number);
	void WholeNumber(const PString & number);
	bool Command(const PString & command);

	void Run(int milliseconds);	// the phone lives for this long
	void SendTone();

	PString m_phoneIp, m_adapterIp, m_login, m_pin;
	bool m_raw, m_speakerWorks;
	int m_ras, m_rtp, m_signalling;
	H225_EndpointIdentifier m_endpointId;
	OpalGloballyUniqueID m_callId;
	PBYTEArray m_received;	// not yet a whole message

	sockaddr_in m_far;	// where the adapter wants our sound
	bool m_hasFar;
	int m_packets, m_loudPackets;

	bool m_lineOpen, m_ringing;
	int m_openIn;		// milliseconds until the speaker is on, -1 = not opening
	PString m_screen;	// the line of the display that shows the number
	bool m_echo;		// the phone itself shows the keys that are pressed
};

PCREATE_PROCESS(SimPhone)

static sockaddr_in Address(const char * ip, int port)
{
	sockaddr_in address = {};
	address.sin_family = AF_INET;
	address.sin_port = htons(port);
	inet_pton(AF_INET, ip, &address.sin_addr);
	return address;
}

static int Socket(int type, const char * ip, int port)
{
	int fd = socket(AF_INET, type, 0), on = 1;
	setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
	sockaddr_in address = Address(ip, port);
	if (bind(fd, (sockaddr *)&address, sizeof(address)) != 0) {
		printf("ERROR: %s port %d is not free. Is another simulated phone running?\n", ip, port);
		exit(1);
	}
	return fd;
}

static void SetTransport(H225_TransportAddress & transport, const char * ip, int port)
{
	transport.SetTag(H225_TransportAddress::e_ipAddress);
	H225_TransportAddress_ipAddress & address = transport;
	inet_pton(AF_INET, ip, address.m_ip.GetPointer(4));
	address.m_port = port;
}

static void SetTransport(H245_TransportAddress & transport, const char * ip, int port)
{
	transport.SetTag(H245_TransportAddress::e_unicastAddress);
	H245_UnicastAddress & unicast = transport;
	unicast.SetTag(H245_UnicastAddress::e_iPAddress);
	H245_UnicastAddress_iPAddress & address = unicast;
	inet_pton(AF_INET, ip, address.m_network.GetPointer(4));
	address.m_tsapIdentifier = port;
}

static void SetAlias(H225_ArrayOf_AliasAddress & aliases, const PString & number)
{
	aliases.SetSize(1);
	H323SetAliasAddress(number, aliases[0], H225_AliasAddress::e_dialedDigits);
}

static void SetVendor(H225_VendorIdentifier & vendor)
{
	vendor.m_vendor.m_t35CountryCode = 181;
	vendor.m_vendor.m_t35Extension = 0;
	vendor.m_vendor.m_manufacturerCode = 16726;
	vendor.IncludeOptionalField(H225_VendorIdentifier::e_productId);
	vendor.m_productId = "IP_Phone_9670";
}

static void SetAvayaData(H225_NonStandardParameter & parameter, const BYTE * data, PINDEX size)
{
	parameter.m_nonStandardIdentifier.SetTag(H225_NonStandardIdentifier::e_object);
	((PASN_ObjectId &)parameter.m_nonStandardIdentifier).SetValue(AvayaRas);
	parameter.m_data = PASN_OctetString((const char *)data, size);
}

SimPhone::SimPhone()
	: PProcess("avaya-9670g-sip-adapter", "simphone"), m_raw(false), m_speakerWorks(true), m_ras(-1), m_rtp(-1), m_signalling(-1),
	m_far(), m_hasFar(false), m_packets(0), m_loudPackets(0), m_lineOpen(false), m_ringing(false), m_openIn(-1), m_echo(false)
{
}

// ---------------------------------------------------------------- login

void SimPhone::SendRas(H225_RasMessage & msg)
{
	PPER_Stream stream;
	msg.Encode(stream);
	stream.CompleteEncoding();
	sockaddr_in adapter = Address(m_adapterIp, 1719);
	sendto(m_ras, stream.GetPointer(), stream.GetSize(), 0, (sockaddr *)&adapter, sizeof(adapter));
}

bool SimPhone::ReceiveRas(H225_RasMessage & msg)
{
	pollfd p = { m_ras, POLLIN, 0 };
	if (poll(&p, 1, 3000) <= 0)
		return false;
	BYTE buffer[4000];
	ssize_t size = recv(m_ras, buffer, sizeof(buffer), 0);
	if (size <= 0)
		return false;
	PPER_Stream stream(buffer, size);
	return msg.Decode(stream);
}

// The adapter's challenge, encrypted with the PIN
void SimPhone::SetLoginToken(H225_RegistrationRequest & rrq, const H235_ClearToken & challenge)
{
	PPER_Stream stream;
	challenge.Encode(stream);
	stream.CompleteEncoding();

	BYTE key[8] = {};
	for (PINDEX i = 0; i < m_pin.GetLength(); ++i)
		key[i % 8] ^= m_pin[i];
	EVP_CIPHER_CTX * context = EVP_CIPHER_CTX_new();
	if (!EVP_EncryptInit_ex(context, EVP_des_ecb(), NULL, key, NULL)) {
		puts("ERROR: OpenSSL has no DES. Start this with the \"phone\" script, which turns it on.");
		exit(1);
	}
	H235CryptoHelper helper;
	std::vector<BYTE> encrypted(stream.GetSize() + 16);
	int size = 0, rest = 0;
	helper.EncryptUpdateCTS(context, encrypted.data(), &size, stream.GetPointer(), stream.GetSize());
	helper.EncryptFinalCTS(context, encrypted.data() + size, &rest);
	EVP_CIPHER_CTX_free(context);

	rrq.IncludeOptionalField(H225_RegistrationRequest::e_cryptoTokens);
	rrq.m_cryptoTokens.SetSize(1);
	rrq.m_cryptoTokens[0].SetTag(H225_CryptoH323Token::e_cryptoEPPwdEncr);
	H235_ENCRYPTED<H235_EncodedPwdCertToken> & token = (H235_ENCRYPTED<H235_EncodedPwdCertToken> &)rrq.m_cryptoTokens[0];
	token.m_algorithmOID.SetValue(DesEcb);
	token.m_encryptedData.SetValue(encrypted.data(), size + rest);
}

bool SimPhone::Login()
{
	H225_RasMessage request;
	request.SetTag(H225_RasMessage::e_gatekeeperRequest);
	H225_GatekeeperRequest & grq = request;
	grq.m_requestSeqNum = 1;
	grq.m_protocolIdentifier.SetValue(ProtocolId);
	SetTransport(grq.m_rasAddress, m_phoneIp, RasPort);
	grq.m_endpointType.IncludeOptionalField(H225_EndpointType::e_vendor);
	SetVendor(grq.m_endpointType.m_vendor);
	grq.m_endpointType.IncludeOptionalField(H225_EndpointType::e_terminal);
	grq.IncludeOptionalField(H225_GatekeeperRequest::e_endpointAlias);
	SetAlias(grq.m_endpointAlias, m_login);
	grq.IncludeOptionalField(H225_GatekeeperRequest::e_nonStandardData);
	const BYTE discovery[] = { 0x85, 0x01, 0x40 };
	SetAvayaData(grq.m_nonStandardData, discovery, sizeof(discovery));
	// A 9670G offers both ciphers, and sends no usable login when the gatekeeper picks CTS
	grq.IncludeOptionalField(H225_GatekeeperRequest::e_authenticationCapability);
	grq.m_authenticationCapability.SetSize(2);
	grq.m_authenticationCapability[0].SetTag(H235_AuthenticationMechanism::e_pwdSymEnc);
	grq.m_authenticationCapability[1].SetTag(H235_AuthenticationMechanism::e_keyExch);
	((PASN_ObjectId &)grq.m_authenticationCapability[1]).SetValue(DesCts);
	grq.IncludeOptionalField(H225_GatekeeperRequest::e_algorithmOIDs);
	grq.m_algorithmOIDs.SetSize(2);
	grq.m_algorithmOIDs[0].SetValue(DesEcb);
	grq.m_algorithmOIDs[1].SetValue(DesCts);
	SendRas(request);

	H225_RasMessage reply;
	if (!ReceiveRas(reply) || reply.GetTag() != H225_RasMessage::e_gatekeeperConfirm) {
		puts("ERROR: the adapter doesn't answer (GRQ). Check avaya-status.");
		return false;
	}
	const H225_GatekeeperConfirm & gcf = reply;
	const PString cipher = gcf.HasOptionalField(H225_GatekeeperConfirm::e_algorithmOID) ? gcf.m_algorithmOID.AsString() : PString("none");

	H225_RasMessage registration;
	registration.SetTag(H225_RasMessage::e_registrationRequest);
	H225_RegistrationRequest & rrq = registration;
	rrq.m_requestSeqNum = 2;
	rrq.m_protocolIdentifier.SetValue(ProtocolId);
	rrq.m_discoveryComplete = true;
	rrq.m_callSignalAddress.SetSize(1);
	SetTransport(rrq.m_callSignalAddress[0], m_phoneIp, SignalPort);
	rrq.m_rasAddress.SetSize(1);
	SetTransport(rrq.m_rasAddress[0], m_phoneIp, RasPort);
	rrq.m_terminalType.IncludeOptionalField(H225_EndpointType::e_terminal);
	rrq.IncludeOptionalField(H225_RegistrationRequest::e_terminalAlias);
	SetAlias(rrq.m_terminalAlias, m_login);
	SetVendor(rrq.m_endpointVendor);
	rrq.IncludeOptionalField(H225_RegistrationRequest::e_nonStandardData);
	// The station description. The six bytes after 06 are the MAC address, a made-up one here.
	const BYTE station[] = { 0x09, 0x81, 0x01, 0x00, 0x26, 0x1e, 0x9e, 0x00, 0x01, 0x20, 0x01, 0x00, 0x06, 0x02, 0x00, 0x00, 0x00, 0x00, 0x01,
		0x01, 0x00, 0x05, 0xc0, 0x02, 0x00, 0x00, 0x2f, 0x01, 0x00, 0x01, 0x80, 0x01, 0x00, 0x01, 0x00 };
	SetAvayaData(rrq.m_nonStandardData, station, sizeof(station));
	if (cipher == DesEcb && gcf.HasOptionalField(H225_GatekeeperConfirm::e_tokens) && gcf.m_tokens.GetSize() > 0)
		SetLoginToken(rrq, gcf.m_tokens[0]);
	SendRas(registration);

	H225_RasMessage answer;
	if (!ReceiveRas(answer) || answer.GetTag() != H225_RasMessage::e_registrationConfirm) {
		printf("LOGIN FAILED (cipher %s): check the login and PIN\n", (const char *)cipher);
		return false;
	}
	const H225_RegistrationConfirm & rcf = answer;
	m_endpointId = rcf.m_endpointIdentifier;
	return true;
}

// A 9670G shows "Connecting" until the switch opens this connection
void SimPhone::WaitForSwitch()
{
	int listener = Socket(SOCK_STREAM, m_phoneIp, SignalPort);
	listen(listener, 1);
	if (!Login())
		exit(2);
	pollfd p = { listener, POLLIN, 0 };
	if (poll(&p, 1, 20000) <= 0) {
		puts("STUCK ON CONNECTING: the adapter didn't open the connection");
		exit(3);
	}
	m_signalling = accept(listener, NULL, NULL);
	close(listener);
}

// Opens the phone's one and only call, which stays up as long as it is logged in
void SimPhone::SendSetup()
{
	Q931 q931;
	q931.BuildSetup(1);
	H225_H323_UserInformation uuie;
	uuie.m_h323_uu_pdu.m_h323_message_body.SetTag(H225_H323_UU_PDU_h323_message_body::e_setup);
	H225_Setup_UUIE & setup = uuie.m_h323_uu_pdu.m_h323_message_body;
	setup.m_protocolIdentifier.SetValue(ProtocolId);
	setup.m_callIdentifier.m_guid = m_callId;
	setup.m_conferenceID = OpalGloballyUniqueID();
	setup.m_conferenceGoal.SetTag(H225_Setup_UUIE_conferenceGoal::e_create);
	setup.m_callType.SetTag(H225_CallType::e_pointToPoint);
	setup.m_sourceInfo.IncludeOptionalField(H225_EndpointType::e_terminal);
	setup.IncludeOptionalField(H225_Setup_UUIE::e_sourceAddress);
	SetAlias(setup.m_sourceAddress, m_login);
	setup.IncludeOptionalField(H225_Setup_UUIE::e_endpointIdentifier);
	setup.m_endpointIdentifier = m_endpointId;

	// where we want to hear, and in which codec
	H245_OpenLogicalChannel channel;
	channel.m_forwardLogicalChannelNumber = 13;
	channel.m_forwardLogicalChannelParameters.m_dataType.SetTag(H245_DataType::e_nullData);
	channel.m_forwardLogicalChannelParameters.m_multiplexParameters.SetTag(
		H245_OpenLogicalChannel_forwardLogicalChannelParameters_multiplexParameters::e_none);
	channel.IncludeOptionalField(H245_OpenLogicalChannel::e_reverseLogicalChannelParameters);
	H245_OpenLogicalChannel_reverseLogicalChannelParameters & reverse = channel.m_reverseLogicalChannelParameters;
	reverse.m_dataType.SetTag(H245_DataType::e_audioData);
	H245_AudioCapability & codec = reverse.m_dataType;
	codec.SetTag(H245_AudioCapability::e_g711Ulaw64k);
	((PASN_Integer &)codec) = 20;
	reverse.IncludeOptionalField(H245_OpenLogicalChannel_reverseLogicalChannelParameters::e_multiplexParameters);
	reverse.m_multiplexParameters.SetTag(
		H245_OpenLogicalChannel_reverseLogicalChannelParameters_multiplexParameters::e_h2250LogicalChannelParameters);
	H245_H2250LogicalChannelParameters & media = reverse.m_multiplexParameters;
	media.m_sessionID = 1;
	media.IncludeOptionalField(H245_H2250LogicalChannelParameters::e_mediaChannel);
	SetTransport(media.m_mediaChannel, m_phoneIp, RtpPort);
	media.IncludeOptionalField(H245_H2250LogicalChannelParameters::e_mediaControlChannel);
	SetTransport(media.m_mediaControlChannel, m_phoneIp, RtpPort + 1);
	PPER_Stream stream;
	channel.Encode(stream);
	stream.CompleteEncoding();
	setup.IncludeOptionalField(H225_Setup_UUIE::e_fastStart);
	setup.m_fastStart.SetSize(1);
	setup.m_fastStart[0].SetValue(stream);
	SendQ931(q931, uuie);
}

// ---------------------------------------------------------------- signalling

void SimPhone::SendQ931(Q931 & q931, H225_H323_UserInformation & uuie)
{
	PPER_Stream stream;
	uuie.Encode(stream);
	stream.CompleteEncoding();
	q931.SetIE(Q931::UserUserIE, stream);
	PBYTEArray body;
	q931.Encode(body);
	const PINDEX size = body.GetSize() + 4;
	const BYTE tpkt[4] = { 3, 0, (BYTE)(size >> 8), (BYTE)size };
	PBYTEArray packet(tpkt, sizeof(tpkt));
	packet.Concatenate(body);
	send(m_signalling, packet.GetPointer(), packet.GetSize(), MSG_NOSIGNAL);
}

// The phone's messages are LENGTH 38 00 and then the content
void SimPhone::SendCcms(const Bytes & message)
{
	if (m_raw) {
		printf("-> ");
		for (BYTE b : message)
			printf("%02x ", b);
		puts("");
	}
	Q931 q931;
	q931.BuildInformation(1, false);
	H225_H323_UserInformation uuie;
	uuie.m_h323_uu_pdu.m_h323_message_body.SetTag(H225_H323_UU_PDU_h323_message_body::e_information);
	H225_Information_UUIE & information = uuie.m_h323_uu_pdu.m_h323_message_body;
	information.m_protocolIdentifier.SetValue(ProtocolId);
	information.m_callIdentifier.m_guid = m_callId;
	uuie.m_h323_uu_pdu.IncludeOptionalField(H225_H323_UU_PDU::e_nonStandardControl);
	uuie.m_h323_uu_pdu.m_nonStandardControl.SetSize(1);
	H225_NonStandardParameter & control = uuie.m_h323_uu_pdu.m_nonStandardControl[0];
	control.m_nonStandardIdentifier.SetTag(H225_NonStandardIdentifier::e_object);
	((PASN_ObjectId &)control.m_nonStandardIdentifier).SetValue(AvayaCcms);
	control.m_data = PASN_OctetString((const char *)message.data(), message.size());
	SendQ931(q931, uuie);
}

void SimPhone::OnQ931(const PBYTEArray & pdu)
{
	Q931 q931;
	if (!q931.Decode(pdu) || !q931.HasIE(Q931::UserUserIE))
		return;
	H225_H323_UserInformation uuie;
	PPER_Stream stream(q931.GetIE(Q931::UserUserIE));
	if (!uuie.Decode(stream))
		return;
	const H225_H323_UU_PDU & body = uuie.m_h323_uu_pdu;
	if (body.HasOptionalField(H225_H323_UU_PDU::e_nonStandardControl) && body.m_nonStandardControl.GetSize() > 0) {
		const PASN_OctetString & data = body.m_nonStandardControl[0].m_data;
		Bytes message(data.GetSize());
		for (PINDEX i = 0; i < data.GetSize(); ++i)
			message[i] = data[i];
		OnCcms(message);
	}
	if (body.m_h323_message_body.GetTag() == H225_H323_UU_PDU_h323_message_body::e_facility) {
		const H225_Facility_UUIE & facility = body.m_h323_message_body;
		if (facility.HasOptionalField(H225_Facility_UUIE::e_fastStart))
			OnFastStart(facility.m_fastStart);
	} else if (body.m_h323_message_body.GetTag() == H225_H323_UU_PDU_h323_message_body::e_connect) {
		const H225_Connect_UUIE & connect = body.m_h323_message_body;
		if (connect.HasOptionalField(H225_Connect_UUIE::e_fastStart))
			OnFastStart(connect.m_fastStart);
	}
}

// The adapter says where our sound has to go
void SimPhone::OnFastStart(const H225_ArrayOf_PASN_OctetString & fastStart)
{
	for (PINDEX i = 0; i < fastStart.GetSize(); ++i) {
		PPER_Stream stream = fastStart[i].GetValue();
		H245_OpenLogicalChannel channel;
		if (!channel.Decode(stream))
			continue;
		H245_H2250LogicalChannelParameters * media = NULL;
		H245_OpenLogicalChannel_reverseLogicalChannelParameters & reverse = channel.m_reverseLogicalChannelParameters;
		H245_OpenLogicalChannel_forwardLogicalChannelParameters & forward = channel.m_forwardLogicalChannelParameters;
		if (channel.HasOptionalField(H245_OpenLogicalChannel::e_reverseLogicalChannelParameters)
			&& reverse.HasOptionalField(H245_OpenLogicalChannel_reverseLogicalChannelParameters::e_multiplexParameters))
			media = &(H245_H2250LogicalChannelParameters &)reverse.m_multiplexParameters;
		else if (forward.m_multiplexParameters.GetTag()
			== H245_OpenLogicalChannel_forwardLogicalChannelParameters_multiplexParameters::e_h2250LogicalChannelParameters)
			media = &(H245_H2250LogicalChannelParameters &)forward.m_multiplexParameters;
		if (!media || !media->HasOptionalField(H245_H2250LogicalChannelParameters::e_mediaChannel)
			|| media->m_mediaChannel.GetTag() != H245_TransportAddress::e_unicastAddress)
			continue;
		H245_UnicastAddress & unicast = media->m_mediaChannel;
		H245_UnicastAddress_iPAddress & address = unicast;
		m_far = sockaddr_in();
		m_far.sin_family = AF_INET;
		m_far.sin_port = htons(address.m_tsapIdentifier);
		memcpy(&m_far.sin_addr, (const BYTE *)address.m_network, 4);
		m_hasFar = true;
		if (m_raw)
			printf("   sound goes to %s port %d\n", inet_ntoa(m_far.sin_addr), ntohs(m_far.sin_port));
	}
}

// The adapter's messages are LENGTH 38 00 00 and then codes: aN and N bytes, or a single byte
void SimPhone::OnCcms(const Bytes & message)
{
	if (m_raw) {
		printf("<- ");
		for (BYTE b : message)
			printf("%02x ", b);
		puts("");
	}
	for (size_t i = 4; i < message.size(); ) {
		const BYTE code = message[i];
		if ((code & 0xf0) == 0xa0) {
			const size_t size = code & 0x0f;
			if (i + 1 + size > message.size())
				return;
			const Bytes group(message.begin() + i + 1, message.begin() + i + 1 + size);
			OnDisplay(group);
			if (size == 3 && (group[0] & 0xf0) == 0x80 && group[1] >= 0x20 && group[1] <= 0x2f)
				printf("LIGHT %02x %02x %s\n", group[0], group[2], group[1] == 0x20 ? "off" : group[1] == 0x2f ? "on"
					: "blinks");
			i += 1 + size;
			continue;
		}
		switch (code) {
			case 0x4b:
				m_ringing = true;
				puts("RINGING");
				break;
			case 0x40:
				if (m_ringing)
					puts("RINGING STOPPED");
				m_ringing = false;
				break;
			case 0x84:
				if (m_lineOpen)
					puts("LINE CLOSED by the adapter");
				m_lineOpen = false;
				break;
			case 0x88:	// is the line open?
				SendCcms({ 5, 0x38, 0, 0x81, (BYTE)(m_lineOpen ? 2 : 1) });
				break;
			case 0x89:	// on the real phone this answers a ringing call too
				if (m_lineOpen)
					break;
				puts(m_ringing ? "SPEAKER ANSWERS THE RINGING CALL" : "SPEAKER ON");
				if (m_speakerWorks)
					m_openIn = 40;
				break;
		}
		++i;
	}
	if (message.size() == 7 && message[5] == 0xa0)	// what kind of phone are you?
		SendCcms({ 0x0a, 0x38, 0x47, 0x00, 0xc0, 0x0b, 0x36, 0x70, 0x09, 0x40 });
}

// The rules are from the DCP notes in github.com/weldercat/dcpsymbiont: text past the first two columns makes the phone
// stop showing the keys itself, and clearing the line turns that on again.
void SimPhone::OnDisplay(const Bytes & group)
{
	if (group.size() == 3 && group[0] == 0x83 && group[1] == 0x04 && (group[2] == 0x41 || group[2] == 0x42))
		m_echo = group[2] == 0x41;
	if (group.size() < 2 || group[0] != 0xe3)
		return;
	for (size_t i = 1; i < group.size(); ++i) {
		if (group[i] == 0x1b) {
			if (i + 1 >= group.size() || group[i + 1] != '[')
				break;
			while (i < group.size() && group[i] != 'H' && group[i] != 'K')
				++i;
			if (i < group.size() && group[i] == 'K') {
				m_screen = PString();
				m_echo = true;
			}
			continue;
		}
		m_screen += group[i] == 0x01 ? 'a' : (char)group[i];	// "a=" is the name of the line
		if (m_screen.GetLength() > 2)
			m_echo = false;
	}
}

// ---------------------------------------------------------------- what a person does

void SimPhone::Handset(bool up)
{
	m_lineOpen = up;
	if (up)
		m_ringing = false;
	SendCcms({ 5, 0x38, 0, 0x80, (BYTE)(up ? 2 : 1) });
}

void SimPhone::Key(char key)
{
	const BYTE code = key == '0' ? 10 : key == '*' ? 11 : key == '#' ? 12 : key - '0';
	SendCcms({ 5, 0x38, 0, 0x7f, code });
	if (m_lineOpen && m_echo)
		m_screen += key;
}

void SimPhone::Button(BYTE group, BYTE number)
{
	SendCcms({ 5, 0x38, 0, group, number });
}

// Contacts, the call log and the phone's own Redial send the number in one message
void SimPhone::WholeNumber(const PString & number)
{
	const BYTE size = number.GetLength();
	Bytes message = { (BYTE)(size + 8), 0x38, 0x37, (BYTE)(size + 4), 0, 0, 3 };
	for (PINDEX i = 0; i < number.GetLength(); ++i)
		message.push_back(number[i]);
	message.push_back(0);
	SendCcms(message);
}

bool SimPhone::Command(const PString & command)
{
	const PINDEX colon = command.Find(':');
	const PString name = command.Left(colon), value = colon == P_MAX_INDEX ? PString() : command.Mid(colon + 1);
	if (command == "up" || command == "down")
		Handset(command == "up");
	else if (name == "wait" && value.AsInteger() > 0) {
		m_packets = m_loudPackets = 0;
		Run(value.AsInteger() * 1000);
		printf("SOUND %d packets, %d with a tone\n", m_packets, m_loudPackets);
		const PString number = m_screen.Left(2) == "a=" ? m_screen.Mid(2) : m_screen;
		if (!number.IsEmpty())
			printf("NUMBER ON SCREEN %s\n", (const char *)number);
	} else if (command == "ring") {
		for (int i = 0; i < 200 && !m_ringing; ++i)
			Run(100);
		if (!m_ringing) {
			puts("NEVER RANG");
			exit(4);
		}
	} else if (name == "call" && !value.IsEmpty() && value.GetLength() < 30)
		WholeNumber(value);
	else if ((name == "button" || name == "module") && value.GetLength() == 2 && value.FindSpan("0123456789abcdefABCDEF") == P_MAX_INDEX)
		Button(name == "button" ? 0x60 : 0x61, value.AsUnsigned(16));
	else if (!command.IsEmpty() && command.FindSpan("0123456789*#") == P_MAX_INDEX) {
		for (PINDEX i = 0; i < command.GetLength(); ++i) {
			Key(command[i]);
			Run(200);
		}
	} else
		return false;
	return true;
}

// ---------------------------------------------------------------- time passes

// 20 ms of a loud 500 Hz square wave in u-law
void SimPhone::SendTone()
{
	static WORD sequence = 0;
	static DWORD timestamp = 0;
	BYTE packet[172] = { 0x80, 0 };
	packet[2] = sequence >> 8;
	packet[3] = (BYTE)sequence++;
	const DWORD time = htonl(timestamp);
	timestamp += 160;
	memcpy(packet + 4, &time, 4);
	packet[8] = 1;
	for (int i = 0; i < 160; ++i)
		packet[12 + i] = (i / 8) % 2 ? 0x90 : 0x10;
	sendto(m_rtp, packet, sizeof(packet), 0, (sockaddr *)&m_far, sizeof(m_far));
}

void SimPhone::Run(int milliseconds)
{
	for (int passed = 0; passed < milliseconds; passed += 20) {
		if (m_openIn >= 0 && (m_openIn -= 20) < 0)
			Handset(true);	// the speaker counts as a lifted handset
		if (m_hasFar)
			SendTone();
		usleep(20000);

		BYTE buffer[4000];
		ssize_t size;
		while ((size = recv(m_rtp, buffer, sizeof(buffer), MSG_DONTWAIT)) > 0) {
			++m_packets;
			int loud = 0;
			for (ssize_t i = 12; i < size; ++i)
				if ((buffer[i] & 0x7f) < 0x60)
					++loud;
			if (loud > 20)
				++m_loudPackets;
		}
		while ((size = recv(m_signalling, buffer, sizeof(buffer), MSG_DONTWAIT)) > 0) {
			const PINDEX old = m_received.GetSize();
			m_received.SetSize(old + size);
			memcpy(m_received.GetPointer() + old, buffer, size);
		}
		if (size == 0) {
			puts("CONNECTION CLOSED by the adapter");
			exit(5);
		}
		while (m_received.GetSize() > 4) {
			const PINDEX length = m_received[2] * 256 + m_received[3];
			if (length < 4 || m_received.GetSize() < length)
				break;
			const PBYTEArray pdu((const BYTE *)m_received + 4, length - 4);
			const PBYTEArray rest((const BYTE *)m_received + length, m_received.GetSize() - length);
			m_received = rest;
			OnQ931(pdu);
		}
	}
}

void SimPhone::Main()
{
	setvbuf(stdout, NULL, _IOLBF, 0);
	PArgList & args = GetArguments();
	args.Parse("-phone: -adapter: -login: -pin: -raw. -no-speaker.", FALSE);
	m_phoneIp = args.GetOptionString("phone");
	m_adapterIp = args.GetOptionString("adapter");
	m_login = args.GetOptionString("login");
	m_pin = args.GetOptionString("pin");
	m_raw = args.HasOption("raw");
	m_speakerWorks = !args.HasOption("no-speaker");
	if (m_phoneIp.IsEmpty() || m_adapterIp.IsEmpty() || m_login.IsEmpty() || m_pin.IsEmpty()) {
		puts("usage: simphone --phone IP --adapter IP --login NUMBER --pin PIN [--raw] [--no-speaker] COMMAND...");
		exit(1);
	}

	m_ras = Socket(SOCK_DGRAM, m_phoneIp, RasPort);
	m_rtp = Socket(SOCK_DGRAM, m_phoneIp, RtpPort);
	WaitForSwitch();
	SendSetup();
	Run(3000);
	printf("LOGGED IN as %s\n", (const char *)m_login);
	for (PINDEX i = 0; i < args.GetCount(); ++i) {
		printf("> %s\n", (const char *)args[i]);
		if (!Command(args[i])) {
			printf("ERROR: unknown command %s\n", (const char *)args[i]);
			exit(1);
		}
	}
	exit(0);
}
