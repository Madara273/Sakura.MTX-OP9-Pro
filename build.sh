#!/bin/bash
# Build the OnePlus 9 Pro kernel with Make or Bazel/Kleaf.
# Semi-automatic script suitable for use in Ubuntu, Debian, Kali and NetHunter
# Author Madara273
# ----------------------------------------------------------------------------

# ---- Define colors (real ESC via $'...') ----
GREEN=$'\033[0;32m'
RED=$'\033[0;31m'
YELLOW=$'\033[1;33m'
PURPLE=$'\033[0;35m'
MAGENTA=$'\033[1;35m'
LGREEN=$'\033[92m'
CYAN=$'\033[0;36m'
BLUE=$'\033[0;34m'
GREY=$'\033[38;5;250m'   # light grey (256-color)
DARK_GREY=$'\033[38;5;240m'
NC=$'\033[0m'            # reset

build_with_bazel() (
	local jobs=$1 kernel_dir workspace groups project project_list tool
	local -a dependencies=()
	local sync_needed=false
	groups=ddk,ddk-external,lemonadep
	if [[ ! "$jobs" =~ ^[1-9][0-9]*$ ]]; then
		printf 'Invalid job count: %s\n' "$jobs" >&2
		exit 2
	fi
	for tool in repo git zip unzip; do
		command -v "$tool" >/dev/null 2>&1 || {
			printf '%s is required for the Bazel build.\n' "$tool" >&2
			exit 1
		}
	done

	kernel_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P) || exit 1
	workspace=$(realpath -m -- "${KLEAF_WORKSPACE:-$kernel_dir/../LEMONADEP_KLEAF}") || exit 1
	if [[ "$workspace/" == "$kernel_dir/"* ]]; then
		printf 'KLEAF_WORKSPACE must be outside the kernel source directory.\n' >&2
		exit 1
	fi
	mkdir -p -- "$workspace" && cd -- "$workspace" || exit 1
	if [[ -e common || -L common ]]; then
		if [[ ! -L common || "$(realpath -e -- common)" != "$kernel_dir" ]]; then
			printf '%s/common already belongs to another checkout. Set KLEAF_WORKSPACE to a different directory.\n' "$workspace" >&2
			exit 1
		fi
	else
		ln -s -- "$kernel_dir" common || exit 1
	fi

	if [[ ! -s .repo/manifest.xml ]]; then
		repo init -u https://android.googlesource.com/kernel/manifest \
			-b common-android16-6.12 --depth=1 --no-use-superproject -g "$groups" || exit $?
	fi
	mkdir -p .repo/local_manifests || exit 1
	if ! cmp -s common/bazel/lemonadep.xml .repo/local_manifests/lemonadep.xml; then
		cp common/bazel/lemonadep.xml .repo/local_manifests/lemonadep.xml || exit 1
	fi
	project_list=$(repo list -ap -g "$groups") || exit $?
	# Keep the developer's local kernel checkout and sync only the Kleaf dependencies.
	while IFS= read -r project; do
		[[ -n "$project" && "$project" != common ]] || continue
		dependencies+=("$project")
		[[ -e "$project/.git" ]] || sync_needed=true
	done <<< "$project_list"
	if [[ ${#dependencies[@]} -eq 0 ]]; then
		printf 'No Kleaf dependencies were found in the Repo manifest.\n' >&2
		exit 1
	fi
	if [[ "$sync_needed" == true || ! -x tools/bazel ]] ||
		! cmp -s common/bazel/lemonadep.xml .repo/lemonadep-kleaf-sync.xml; then
		repo sync -c --fail-fast -j "$jobs" "${dependencies[@]}" || exit $?
		cp common/bazel/lemonadep.xml .repo/lemonadep-kleaf-sync.xml || exit 1
	fi

	exec tools/bazel --bazelrc=common/bazel/lemonadep.bazelrc run \
		--jobs="$jobs" //common:kernel_lemonadep_dist
)

case ${1:-} in
	--bazel) build_with_bazel "${2:-$(nproc --all)}"; exit $? ;;
	-h|--help)
		printf '%s\n' \
			'Usage: ./build.sh [jobs]          Select Make or Bazel interactively' \
			'       ./build.sh --bazel [jobs]  Set up Kleaf and build without prompts' \
			'Set KLEAF_WORKSPACE to override the default ../LEMONADEP_KLEAF.' \
			'Bazel writes the boot images and AnyKernel3 ZIP to out/lemonadep/dist in that workspace.'
		exit 0 ;;
esac

# ---- Set Eastern Time timezone ----
export TZ=Europe/Kiev # Enter your time zone

# ---- random_color - generates a random color for output to the terminal ----
random_color() {
	local colors=($GREEN $RED $YELLOW $PURPLE $BLUE)	# Array of colors
	local random_index=$((RANDOM % ${#colors[@]}))		# Random index
	echo -e "${colors[$random_index]}"			# For color interpretation
}

# ---- Get information about the distribution and its version ----
. /etc/os-release 2>/dev/null || { OS=$(uname -s); VERSION_ID=$(uname -r); }

# ---- Output information to the terminal -----
echo -e "\n$(random_color)━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━"
echo -e "    - OS: $NAME $VERSION_ID"
echo -e "    - Kernel: $(uname -r)"
echo -e "━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━${NC}\n"

# ----  ASCII Art Logo with random colors ----
ascii_art_logo() {
	echo -e "
$(random_color)********************************SAKURA********************************${NC}
$(random_color) ______ ______ _______ _______ _______ _______ ___ ___ ______ _______ ${NC}
$(random_color)|   __ \   __ \       |_     _|       |_     _|   |   |   __ \    ___|${NC}
$(random_color)|    __/      <   -   | |   | |   -   | |   |  \     /|    __/    ___|${NC}
$(random_color)|___|  |___|__|_______| |___| |_______| |___|   |___| |___|  |_______|${NC}
"
}

# ---- Prompt user for input ----
echo -e "${PURPLE}Enter KBUILD_USER:${NC}"
read -t 5 -rp "KBUILD_USER: " KBUILD_USER
KBUILD_USER="${KBUILD_USER:-Madara273}"	# If user doesn't enter a value, use "Madara273"
echo "$KBUILD_USER"	# Output the value of KBUILD_USER

echo -e "${PURPLE}Enter KBUILD_HOST:${NC}"
read -t 5 -rp "KBUILD_HOST: " KBUILD_HOST
KBUILD_HOST="${KBUILD_HOST:-Kali_GNU/Linux-2026.2}"	# If user doesn't enter a value, use "Kali_GNU/Linux-2026.2"
echo "$KBUILD_HOST"	# Output the value of KBUILD_HOST

# ---- Set environment variables and Target Variables ----
THREAD="${1:-$(nproc --all)}"
TARGET_ARCH="arm64"
TARGET_SUBARCH="arm64"
TARGET_CROSS_COMPILE_COMPAT="arm-linux-gnueabi-"
TARGET_BUILD_USER="$KBUILD_USER"
TARGET_BUILD_HOST="$KBUILD_HOST"
TARGET_DEVICE="lahaina-qgki"
TARGET_PRODUCT="$TARGET_DEVICE"
TARGET_OUT="$(pwd)/../SAKURA_OUT"
TARGET_DTC_FLAGS="-q"

TARGET_CC="clang"
TARGET_HOSTLD="ld.lld"
TARGET_CROSS_COMPILE="aarch64-linux-gnu-"
CC_ADDITIONAL_FLAGS="LLVM_IAS=1 LLVM=1 -Wno-error=unused-function"

TARGET_COMPILER_STRING="$COMPILER_STRING"
TARGET_LD_VERSION="$LD_VERSION"
TARGET_CC_VERSION="$CC_VERSION"

# ---- Final kernel build parameters ----
FINAL_KERNEL_BUILD_PARA="ARCH=$TARGET_ARCH \
			 SUBARCH=$TARGET_SUBARCH \
			 HOSTLD=$TARGET_HOSTLD \
			 CC=$TARGET_CC \
			 CROSS_COMPILE=$TARGET_CROSS_COMPILE \
			 CROSS_COMPILE_COMPAT=$TARGET_CROSS_COMPILE_COMPAT \
			 CLANG_TRIPLE=$TARGET_CROSS_COMPILE \
			 $CC_ADDITIONAL_FLAGS \
			 DTC_FLAGS=$TARGET_DTC_FLAGS \
			 O=$TARGET_OUT \
			 CC_VERSION=$TARGET_CC_VERSION \
			 LD_VERSION=$TARGET_LD_VERSION \
			 TARGET_PRODUCT=$TARGET_DEVICE \
			 KBUILD_COMPILER_STRING=$TARGET_COMPILER_STRING \
			 KBUILD_BUILD_USER=$TARGET_BUILD_USER \
			 KBUILD_BUILD_HOST=$TARGET_BUILD_HOST \
			 -j$THREAD"

# ----  Defconfig parameters ----
DEFCONFIG_PATH=arch/arm64/configs
DEFCONFIG_NAME="lemonadep_defconfig"

# ---- Time parameters ----
START_SEC=$(date +%s)
CURRENT_TIME=$(date '+%Y%m%d-%H%M')

# ---- Existing ZIP signing key ----
SIGNER_DIR="${SIGNER_DIR:-${HOME:-/tmp}/.sakura}"
KEYSTORE="$SIGNER_DIR/keystore.p12"
PASSFILE="$SIGNER_DIR/.store_pass"
ALIASFILE="$SIGNER_DIR/.alias"

# ---- Logging / Output ----
AK3_PATH="$TARGET_OUT/AnyKernel3"
LOG_FILE="$AK3_PATH/build.log"
WARNING_PATTERN="warning"
ERROR_PATTERN="error"
NORMAL_PATTERN="normal"

# ---- Getting information about git remote, branch and commit ----
remote=$(git remote -v 2>&1 | grep push | head -n1 | cut -f2 | sed "s/(push)//" | cut -f4 -d "/")
domain=$(git remote -v 2>&1 | grep push | head -n1 | cut -f2 | sed "s/(push)//" | cut -f5 -d "/" | xargs)
branch=$(git status 2>&1 | grep "On branch" | sed -e 's/On branch //g')
commit=$(git rev-parse --short=8 HEAD)

# ----  Kernel DIR ----
KERNEL_DIR=$(pwd)
echo -e "${GREEN}$KERNEL_DIR${NC}"

# ---- Function to display build information ----
display_build_info(){
	echo -e "${PURPLE}***************Sakura-Kernel**************${NC}"
	echo -e "PRODUCT: $TARGET_DEVICE"
	echo -e "USER: $KBUILD_USER"
	echo -e "HOST: $KBUILD_HOST"
	echo -e "SUBLEVEL: $(grep -E '^SUBLEVEL =' Makefile | awk '{print $3}')"
	echo -e "${PURPLE}***************Device-Builder**************${NC}"
	echo -e "BUILD_DEVICE: $(lsb_release -a 2>/dev/null | grep Description | cut -d: -f2 | xargs)"
	echo -e "Compiler: $($TARGET_CC --version | head -n 1)"
	echo -e "Core count: $(nproc)"
	echo -e "Build Date: $(date +"%Y-%m-%d %H:%M")"
	echo -e "${PURPLE}*************last commit details***********${NC}"
	echo -e "Last commit (name): $(git log -1 --pretty=format:%s)"
	echo -e "Last commit (hash): $(git log -1 --pretty=format:%H)"
	echo -e "${PURPLE}*******************************************${NC}"
}

# ---- Function for interactive action selection with timeout ----
choose_action(){
	local choice

	while true; do
		echo -e "Choose an action:"
		echo -e "${GREEN}1.👉 Install necessary packages${NC}"
		echo -e "${GREEN}2.👉 Build with Make and Neutron Clang (default)${NC}"
		echo -e "${GREEN}3.👉 Exit program${NC}"
		echo -e "${GREEN}4.👉 Clean_Sakura-out${NC}"
		echo -e "${GREEN}5.👉 Build with Bazel/Kleaf${NC}"

		choice=""
		read -r -t 5 -p "Enter the action number (1–5) [2]: " choice || choice=2
		choice="${choice:-2}"

		case "$choice" in
			1 ) install_packages || return $?;;
			2 ) compile_kernel; return $?;;
			3 ) return 0;;
			4 ) clean || return $?;;
			5 ) build_with_bazel "$THREAD"; return $?;;
			* ) echo -e "${RED}Invalid choice. Please enter a number from 1 to 5.${NC}";;
		esac
	done
}

# ---- Install packages ----
install_packages(){
	local -a packages

	echo -e "${YELLOW}Starting package installation...${NC}"
	[ -f /etc/arch-release ] && {
		packages=(
			bc bison base-devel zstd clang
			lld flex gnupg gperf ccache
			lz4 sdl12-compat libxml2 libpng schedtool
			squashfs-tools libxslt zlib ncurses bzip2
			git gcc openssl aarch64-linux-gnu-gcc gcc-arm-linux-gnueabi
			llvm python-pip cpio binutils zip
			dtc jdk21-openjdk
		)
		sudo pacman -S --needed --noconfirm "${packages[@]}" || return $?
	} || {
		packages=(
			bc bison build-essential zstd clang
			lld flex gnupg gperf ccache
			liblz4-tool libsdl1.2-dev libxml2 libxml2-utils pngcrush
			schedtool squashfs-tools xsltproc zlib1g-dev libncurses5-dev
			bzip2 git gcc g++ libssl-dev
			openssl gcc-aarch64-linux-gnu gcc-arm-linux-gnueabi llvm python3-pip
			cpio binutils zip device-tree-compiler default-jre
			openjdk-21-jdk
		)
		sudo apt-get install -y "${packages[@]}" || return $?
	}

	echo -e "${GREEN}Necessary packages successfully installed.${NC}"
}

# ---- Function to check for necessary tools ----
check_tools(){
	echo -e "${YELLOW}Checking for necessary tools...${NC}"

	command -v clang >/dev/null 2>&1 || { echo -e "${RED}clang is not installed.${NC}"; exit 1; }
	# Kbuild compiles scripts/dtc/dtc for the device trees.
	for tool in make python3 zip unzip; do
		command -v "$tool" >/dev/null 2>&1 || { echo -e "${RED}$tool is not installed.${NC}"; exit 1; }
	done

	echo -e "${GREEN}All necessary tools are installed.${NC}"
}

# ---- Function to create default kernel configuration ----
make_defconfig(){
	echo -e "${YELLOW}------------------------------${NC}"
	echo -e "${YELLOW} Generating kernel configuration...${NC}"
	local defconfig_file="$DEFCONFIG_PATH/$DEFCONFIG_NAME"
	local defconfig_snapshot="$TARGET_OUT/.config.defconfig"
	local config_target="$DEFCONFIG_NAME"
	# olddefconfig preserves existing values, including stale defconfig defaults.
	if [ -f "$TARGET_OUT/.config" ] && cmp -s "$defconfig_file" "$defconfig_snapshot"; then
		config_target=olddefconfig
	fi
	make $FINAL_KERNEL_BUILD_PARA "$config_target" || { echo -e "${RED}Failed to prepare kernel configuration.${NC}"; exit 1; }
	if [ "$config_target" = "$DEFCONFIG_NAME" ]; then
		cp "$defconfig_file" "$defconfig_snapshot" || exit 1
	fi
	echo -e "${GREEN}Kernel configuration is ready.${NC}"
	echo -e "${YELLOW}------------------------------${NC}"
}

prepare_ksu_headers(){
	grep -q '^CONFIG_KSU=[ym]$' "$TARGET_OUT/.config" || return 0

	# The preinit userspace runner needs sanitised UAPI headers, independently
	# of CONFIG_HEADERS_INSTALL and without installing headers system-wide.
	echo -e "${DARK_GREY}Preparing UAPI headers for KernelSU preinit...${NC}"
	(
		set -o pipefail
		make $FINAL_KERNEL_BUILD_PARA headers 2>&1 |
			while IFS= read -r line || [ -n "$line" ]; do
				printf '%s%s%s\n' "$DARK_GREY" "$line" "$NC"
			done
	) || return $?
	[ -f "$TARGET_OUT/usr/include/linux/unistd.h" ] || {
		echo -e "${RED}KernelSU preinit UAPI headers were not generated.${NC}"
		return 1
	}
}

# ---- Function for building a kernel with color output and countdown ----
build_kernel() {
	echo -e "${YELLOW}---------------------------------------${NC}"
	echo -e "${YELLOW} Building the kernel...${NC}"
	echo -e "${YELLOW}---------------------------------------${NC}"

	set -e		# Exit on error
	set -o pipefail	# Catch errors or Ctrl+C inside the make | while pipeline

	# ---- Colored logger (stdout + log file) ----
	: > "$LOG_FILE"
	log_echo() {
		local color="$1"
		shift
		local message="$*"

		echo -e "${color}${message}${NC}"
		echo -e "${color}${message}${NC}" >> "$LOG_FILE"
	}

	# ---- Time tracking ----
	START_SEC=$(date +%s)

	TIME_COLOR="$BLUE"

	declare -A COLORS=(
		[normal]="$GREEN"
		[warning]="$PURPLE"
		[error]="$RED"
	)

	# ---- Kernel build with realtime log parsing ----
	make $FINAL_KERNEL_BUILD_PARA Image dtb.img dtbo.img 2>&1 | while IFS= read -r line; do

		CURRENT_SEC=$(date +%s)
		ELAPSED_SEC=$(( CURRENT_SEC - START_SEC ))

		TIME_FMT=$(printf "%02d:%02d" $(( ELAPSED_SEC / 60 )) $(( ELAPSED_SEC % 60 )))

		level="normal"
		[[ $line =~ $WARNING_PATTERN ]] && level="warning"
		[[ $line =~ $ERROR_PATTERN   ]] && level="error"

		log_echo "${TIME_COLOR}${TIME_FMT} ${COLORS[$level]}" "$line"

	done
	local build_status=$?
	if [ "$build_status" -ne 0 ]; then
		return "$build_status"
	fi

	# ---- Total build time ----
	END_SEC=$(date +%s)
	TOTAL_SEC=$(( END_SEC - START_SEC ))

	echo -e "${GREEN}Kernel build took $(( TOTAL_SEC / 60 ))m $(( TOTAL_SEC % 60 ))s${NC}" \
		| tee -a "$LOG_FILE"
}

sign_zip() {
	local archive=$1 signed=$2 key_alias signing_output

	key_alias=$(cat "$ALIASFILE") || return 1
	echo -e "${CYAN}Signing ZIP with timestamp...${NC}"
	if ! signing_output=$(jarsigner -keystore "$KEYSTORE" -storetype PKCS12 \
		-storepass:file "$PASSFILE" -keypass:file "$PASSFILE" \
		-sigalg SHA256withRSA -digestalg SHA-256 -tsa http://timestamp.digicert.com \
		-signedjar "$signed.tmp" "$archive" "$key_alias" 2>&1); then
		rm -f -- "$signed.tmp"
		echo -e "${RED}❌ Signing failed!${NC}" >&2
		printf '%s\n' "$signing_output" >&2
		return 1
	fi
	mv -f -- "$signed.tmp" "$signed" || return 1
	echo -e "${GREEN}✔ Signed successfully: $signed${NC}"
	grep -F 'The timestamp will expire' <<< "$signing_output" || true
}

# ---- Package the built-in kernel ----
generate_flashable() {
	local kernel_version archive signed

	kernel_version=$(make -s --no-print-directory -C "$KERNEL_DIR" kernelversion) || return 1
	archive="$AK3_PATH/Sakura-Beyond-$kernel_version-$CURRENT_TIME.zip"
	signed="${archive%.zip}-signed.zip"

	echo -e "${YELLOW}------------------------------${NC}"
	echo -e "${YELLOW} Generating flashable kernel ${NC}"
	echo -e "${YELLOW}------------------------------${NC}"
	echo -e "${YELLOW} Packing flashable kernel ${NC}"
	"$KERNEL_DIR/scripts/pack-anykernel.sh" "$TARGET_OUT/arch/arm64/boot" \
		"$archive" --original-template || return 1

	if [[ -f "$KEYSTORE" && -f "$PASSFILE" && -f "$ALIASFILE" ]]; then
		echo -e "${YELLOW} Signing ZIP file securely... ${NC}"
		sign_zip "$archive" "$signed" || return 1
		echo -e "${GREEN}✔ Flashable signed zip ready:${NC} $signed"
	else
		echo -e "${GREEN}✔ Flashable zip ready:${NC} $archive"
	fi
	curl -s -X POST http://127.0.0.1:8080/webhook/build_ready > /dev/null
	return 0
}

# ---- Save kernel configuration (Always Save) ----
save_defconfig() {
	echo -e "${YELLOW}------------------------------${NC}"
	echo -e "${YELLOW} Saving kernel configuration...${NC}"
	echo -e "${YELLOW}------------------------------${NC}"

	[ -f "$TARGET_OUT/.config" ] && {
		cp "$TARGET_OUT/.config" "$AK3_PATH/defconfig"
		END_SEC=$(date +%s)
		COST_SEC=$((END_SEC - START_SEC))
		echo -e "${YELLOW}Completed. Kernel configuration saved to ${AK3_PATH}/defconfig${NC}"
		echo -e "${YELLOW}Kernel configuration save took ${COST_SEC} seconds.${NC}"
	} || echo -e "${RED}Error: '$TARGET_OUT/.config' not found. Cannot save configuration.${NC}"
}

# ----  Clean ----
clean() {
	[ -n "$TARGET_OUT" ] && [ "$TARGET_OUT" != / ] || return 1
	echo -e "${YELLOW}Cleaning $TARGET_OUT...${NC}"
	rm -rf -- "$TARGET_OUT" || return 1
	echo -e "${GREEN}Clean completed.${NC}"
}

# ---- Setup colour for the script ----
purple='\033[0;35m'

# Function to show an informational message
msg() {
	echo -e "\e[1;32m$*\e[0m"
}

[Aerr() {
	echo -e "\e[1;41m$*\e[0m"
	exit 1
}

# ---- Function to create a changelog file with the last 200 commits and move it to $TARGET_OUT ----
create_changelog() {
	# Define the filename for the changelog
	local changelog_file="changelog.txt"

	# Use git log to get the last 400 commits and format them
	git log -n 200 --pretty=format:"%h - %s (%an)" > "$changelog_file"

	# Print the location of the changelog file
	msg "${purple}Changelog saved to $changelog_file ${white}"

	# Add a dash before each commit line for better readability
	sed -i -e "s/^/- /" "$changelog_file"

	# Move the changelog file to $TARGET_OUT
	mv "$changelog_file" "$AK3_PATH/"
}

# ----  End Build Info ----
# Function to display kernel version and config information
display_kernel_version_info() {
	local defconfig_file="$DEFCONFIG_PATH/$DEFCONFIG_NAME"
	[ -f "$defconfig_file" ] || { echo -e "${RED}${defconfig_file} not found!${NC}"; return 1; }

	echo -e "${GREEN}===================END_BUILD=================${NC}"
	echo -e "${PURPLE}***************Sakura-Kernel**************${NC}"
	echo -e "USER: $KBUILD_USER"
	echo -e "HOST: $KBUILD_HOST"
	echo -e "${PURPLE}*************last commit details************${NC}"
	echo -e "Last commit (name): $(git log -1 --pretty=format:%s)"
	echo -e "Last commit (hash): $(git log -1 --pretty=format:%H)"
	echo -e "${PURPLE}********************************************${NC}"
	echo -e "VERSION: $(grep -E '^VERSION =' Makefile | awk '{print $3}')"
	echo -e "PATCHLEVEL: $(grep -E '^PATCHLEVEL =' Makefile | awk '{print $3}')"
	echo -e "SUBLEVEL: $(grep -E '^SUBLEVEL =' Makefile | awk '{print $3}')"
	echo -e "EXTRAVERSION: $(grep -E '^EXTRAVERSION =' Makefile | awk '{print $3}')"
	echo -e "NAME: $(grep -E '^NAME =' Makefile | awk '{print $3}')"
	echo -e "CONFIG_LOCALVERSION: $(grep -E '^CONFIG_LOCALVERSION=' "$defconfig_file" | awk -F'=' '{print $2}')"
	echo -e "CONFIG_UNAME_OVERRIDE_STRING: $(grep -E '^CONFIG_UNAME_OVERRIDE_STRING=' "$defconfig_file" | awk -F'=' '{print $2}')"
	echo -e "${PURPLE}**********************************************${NC}"
}

setup_neutron_clang() {
	local toolchain_dir="$1"
	local release="06092026"
	local checksum="531083928c8e37f6b31e324dbfd0b5a8323f989b1c57ff2c1368b889b5b1bd30"
	local asset="neutron-clang-$release.tar.zst"
	local stage

	[ -x "$toolchain_dir/NEUTRON/bin/clang" ] &&
	[ -x "$toolchain_dir/NEUTRON/bin/ld.lld" ] &&
	[ -f "$toolchain_dir/NEUTRON/.release" ] &&
	[ "$(cat "$toolchain_dir/NEUTRON/.release")" = "$release" ] && return 0

	echo -e "${GREEN}Downloading Neutron Clang $release...${NC}"
	stage=$(mktemp -d "$toolchain_dir/.neutron-clang.XXXXXX") || return 1
	curl -fL --retry 3 \
		"https://github.com/Neutron-Toolchains/clang-build-catalogue/releases/download/$release/$asset" \
		-o "$stage/$asset" || {
		echo -e "${RED}Error downloading Neutron Clang!${NC}"
		rm -rf "$stage"
		return 1
	}

	printf '%s  %s\n' "$checksum" "$stage/$asset" | sha256sum --check --status || {
		echo -e "${RED}Neutron Clang archive checksum mismatch!${NC}"
		rm -rf "$stage"
		return 1
	}

	mkdir -p "$stage/install" || { rm -rf "$stage"; return 1; }
	tar --zstd -xf "$stage/$asset" -C "$stage/install" --strip-components=1 &&
	[ -x "$stage/install/bin/clang" ] &&
	[ -x "$stage/install/bin/ld.lld" ] &&
	"$stage/install/bin/clang" --version > /dev/null || {
		echo -e "${RED}Error extracting or validating Neutron Clang!${NC}"
		rm -rf "$stage"
		return 1
	}
	printf '%s\n' "$release" > "$stage/install/.release" || { rm -rf "$stage"; return 1; }

	# Preserve the existing compiler until the replacement is ready.
	[ ! -e "$toolchain_dir/NEUTRON" ] || {
		mv "$toolchain_dir/NEUTRON" "$stage/previous" || { rm -rf "$stage"; return 1; }
	}
	mv "$stage/install" "$toolchain_dir/NEUTRON" || {
		[ ! -e "$stage/previous" ] || mv "$stage/previous" "$toolchain_dir/NEUTRON" || {
			echo -e "${RED}Previous Neutron Clang preserved at $stage/previous${NC}"
			return 1
		}
		rm -rf "$stage"
		return 1
	}
	rm -rf "$stage"
}

setup_toolchains() {
	local TOOLCHAIN_DIR="$(pwd)/../Madara-Built"
	echo -e "${YELLOW}Setting up toolchains in $TOOLCHAIN_DIR...${NC}"
	mkdir -p "$TOOLCHAIN_DIR" || return 1

	setup_neutron_clang "$TOOLCHAIN_DIR" || return 1

	echo -e "${GREEN}Neutron Clang is ready.${NC}"
}

# ---- Kernel compilation function ----
compile_kernel() {
	export PATH="$KERNEL_DIR/../Madara-Built/NEUTRON/bin:$PATH"
	export CLANG_TRIPLE="$TARGET_CROSS_COMPILE"
	export CROSS_COMPILE="$TARGET_CROSS_COMPILE"
	export CROSS_COMPILE_ARM32="$TARGET_CROSS_COMPILE_COMPAT"

	CURRENT_BRANCH=$(git branch --show-current 2>/dev/null || echo "unknown")

	curl -s -X POST "http://127.0.0.1:8080/webhook/start?compiler=Neutron%20Clang&branch=$(echo "$CURRENT_BRANCH" | sed 's/ /%20/g')" > /dev/null

	trap 'echo -e "${RED}Build interrupted! Sending cancelled status...${NC}"; curl -s --connect-timeout 3 --max-time 25 -X POST "http://127.0.0.1:8080/webhook/failed?reason=cancelled" > /dev/null; exit 130' INT TERM

	random_color
	ascii_art_logo
	setup_toolchains || return 1
	check_tools
	mkdir -p "$AK3_PATH" || return 1
	make_defconfig
	if grep -q '^CONFIG_[A-Za-z0-9_]*=m$' "$TARGET_OUT/.config"; then
		echo -e "${RED}Use $DEFCONFIG_NAME with all device drivers built in.${NC}"
		return 1
	fi
	prepare_ksu_headers || return 1
	display_build_info
	create_changelog
	save_defconfig

	{
		build_kernel && \
		generate_flashable && \
		display_kernel_version_info
		} || {
		echo -e "${RED}Error: Kernel build failed. Sending status...${NC}"
		curl -s -X POST http://127.0.0.1:8080/webhook/failed > /dev/null
		exit 1
	}
}

choose_action || exit $?

echo -e "${GREEN}Done.${NC}"

# END CUSTOM BUILD KERNEL SCRIPTS
