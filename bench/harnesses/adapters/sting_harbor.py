"""Harbor external agent: run a checksum-pinned real Sting inside the task container.

Import path: bench.harnesses.adapters.sting_harbor:StingAgent
Requires official harbor==0.24.0. No host subprocess, inner Sting sandbox, --apply,
implicit model, inherited credential, or paid provider is used. The canonical
container must be retained by Harbor (Docker: --ek keep_containers=true).
"""

import asyncio
import hashlib
import ipaddress
import json
from pathlib import Path, PurePosixPath
import shlex
import shutil
import tempfile
from urllib.parse import urlsplit

from pydantic import Field, model_validator
from harbor.agents.base import BaseAgent
from harbor.agents.capabilities import AgentCapabilities
from harbor.agents.options import AgentOptions
from harbor.environments.base import BaseEnvironment
from harbor.models.agent.context import AgentContext
from harbor.utils.trajectory_validator import TrajectoryValidator


class StingOptions(AgentOptions):
    binary_path: Path
    binary_sha256: str = Field(pattern=r"^[0-9a-f]{64}$")
    helper_path: Path
    helper_sha256: str = Field(pattern=r"^[0-9a-f]{64}$")
    helper_provenance_path: Path
    helper_provenance_sha256: str = Field(pattern=r"^[0-9a-f]{64}$")
    provider_base_url: str
    project_dir: str = "/app"
    max_tokens: int = Field(gt=0)
    wall_time_sec: int = Field(gt=0)
    bash_timeout_sec: int = Field(gt=0, le=1800)
    judge_max_failures: int = Field(gt=0)
    cancel_grace_sec: int = Field(default=15, gt=0)
    allow_paid: bool = False

    @model_validator(mode="after")
    def check_pins(self):
        if not PurePosixPath(self.project_dir).is_absolute():
            raise ValueError("project_dir must be absolute inside the canonical environment")
        endpoint = urlsplit(self.provider_base_url)
        if endpoint.scheme not in ("http", "https") or not endpoint.hostname:
            raise ValueError("provider_base_url must be an explicit http(s) endpoint")
        if endpoint.username or endpoint.password or endpoint.query or endpoint.fragment:
            raise ValueError("provider_base_url must not contain credentials, query, or fragment")
        if not self.allow_paid:
            try:
                loopback = ipaddress.ip_address(endpoint.hostname).is_loopback
            except ValueError:
                loopback = False
            if endpoint.scheme != "http" or not loopback:
                raise ValueError("Unpaid mode requires a container-loopback scripted fixture; paid runs require allow_paid=true")
        return self


class StingAgent(BaseAgent):
    capabilities = AgentCapabilities(atif=True)
    options_model = StingOptions

    @staticmethod
    def name() -> str:
        return "sting"

    def version(self) -> str:
        return "sha256:" + self.options.binary_sha256

    def __init__(self, *args, **kwargs):
        super().__init__(*args, **kwargs)
        if not self.model_name or "/" not in self.model_name:
            raise ValueError("An explicit --model provider/model pin is required")
        self.provider = self.model_name.split("/", 1)[0]
        if self.provider not in ("anthropic", "openai"):
            raise ValueError("This adapter supports explicitly pinned anthropic/ or openai/ models")
        self.runtime_dir = None
        self.canonical_env = None
        self.native_package = None
        self.logs_dir.mkdir(parents=True, exist_ok=True, mode=0o700)
        self.logs_dir.chmod(0o700)

    async def checked_exec(self, environment, command, **kwargs):
        result = await environment.exec(command=command, **kwargs)
        if result.return_code:
            raise RuntimeError(f"Container command exited {result.return_code}: {result.stderr or result.stdout}")
        return result

    async def setup(self, environment: BaseEnvironment) -> None:
        if environment.type() not in ("docker", "podman"):
            raise ValueError("Sting must run inside a canonical isolated Docker/Podman environment")
        if not getattr(environment, "_keep_containers", False):
            raise ValueError("Set --ek keep_containers=true: full filesystem retention is required, including failed/cancelled runs")
        if self.mcp_servers or self.skills_dir or self.load_trajectory:
            raise ValueError("MCP, skills injection, and trajectory loading are not implemented by this adapter")
        binary = self.options.binary_path.expanduser().resolve(strict=True)
        with binary.open("rb") as stream:
            digest = hashlib.file_digest(stream, "sha256").hexdigest()
        if digest != self.options.binary_sha256:
            raise ValueError(f"Sting binary SHA256 mismatch: observed {digest}")
        helper = self.options.helper_path.expanduser().resolve(strict=True)
        provenance = self.options.helper_provenance_path.expanduser().resolve(strict=True)
        for path, expected, label in (
            (helper, self.options.helper_sha256, "sting-auth"),
            (provenance, self.options.helper_provenance_sha256, "sting-auth provenance"),
        ):
            with path.open("rb") as stream:
                observed = hashlib.file_digest(stream, "sha256").hexdigest()
            if observed != expected:
                raise ValueError(f"{label} SHA256 mismatch: observed {observed}")
        metadata = json.loads(provenance.read_text(encoding="utf-8"))
        if metadata.get("executable_sha256") != self.options.helper_sha256:
            raise ValueError("Helper provenance does not identify the pinned executable")
        for name in ("upstream", "commit", "archive_sha256", "bun", "target", "native"):
            if not metadata.get(name):
                raise ValueError(f"Helper provenance is missing {name}")
        native_name = "pi_natives.linux-x64-baseline.node"
        native_metadata = metadata["native"]
        if (metadata.get("schema") != 2 or metadata.get("bytecode") is not True
                or metadata.get("format") != "esm" or metadata.get("target") != "bun-linux-x64-baseline"
                or native_metadata.get("filename") != native_name
                or native_metadata.get("packaging") != "adjacent"
                or native_metadata.get("lookup") != "dirname(realpath(process.execPath))"):
            raise ValueError("Canonical execution requires the complete adjacent-native AuthEngine package")
        native = (helper.parent / native_name).resolve(strict=True)
        with native.open("rb") as stream:
            native_digest = hashlib.file_digest(stream, "sha256").hexdigest()
        native_bytes = native.stat().st_size
        if (native_digest != native_metadata.get("source_sha256")
                or native_digest != native_metadata.get("shipped_sha256")
                or native_bytes != native_metadata.get("bytes")):
            raise ValueError("Adjacent native addon does not match the pinned helper provenance")
        self.native_package = {"filename": native_name, "sha256": native_digest, "bytes": native_bytes}
        created = await self.checked_exec(
            environment,
            "python3 -c " + shlex.quote(
                "import json,os,pwd,tempfile; "
                "names=('XDG_CONFIG_HOME','XDG_CONFIG_DIRS','XDG_STATE_HOME','XDG_CACHE_HOME','XDG_DATA_HOME','XDG_DATA_DIRS','XDG_RUNTIME_DIR'); "
                "canonical={key:os.environ[key] for key in names if key in os.environ}; "
                "canonical['HOME']=os.environ.get('HOME') or pwd.getpwuid(os.getuid()).pw_dir; "
                "canonical['TMPDIR']=os.environ.get('TMPDIR') or tempfile.gettempdir(); "
                "print(json.dumps({'runtime_dir':tempfile.mkdtemp(prefix='sting-harbor-',dir='/tmp'),'canonical_env':canonical}))"
            ), timeout_sec=10,
        )
        discovered = json.loads(created.stdout or "")
        self.runtime_dir = discovered["runtime_dir"]
        self.canonical_env = discovered["canonical_env"]
        if not self.runtime_dir.startswith("/tmp/sting-harbor-") or "\n" in self.runtime_dir:
            raise RuntimeError("Container did not return a private Sting runtime directory")
        runtime = PurePosixPath(self.runtime_dir)
        logs = str(runtime / "trajectory")
        code = (
            "import os,pathlib; os.umask(0o077); "
            f"paths={json.dumps([logs])}; "
            "[(pathlib.Path(p).mkdir(parents=True, exist_ok=True), os.chmod(p,0o700)) for p in paths]"
        )
        await self.checked_exec(environment, "python3 -c " + shlex.quote(code), timeout_sec=10)
        await environment.upload_file(binary, str(runtime / "sting"))
        await environment.upload_file(helper, str(runtime / "sting-auth"))
        await environment.upload_file(provenance, str(runtime / "sting-auth.provenance.json"))
        await environment.upload_file(native, str(runtime / native_name))
        await environment.upload_file(Path(__file__).with_name("sting_process.py"), str(runtime / "supervisor.py"))
        verify = (
            "import hashlib,pathlib; "
            f"p=pathlib.Path({str(runtime / 'sting')!r}); "
            f"assert hashlib.sha256(p.read_bytes()).hexdigest()=={digest!r},'uploaded Sting digest mismatch'; "
            "p.chmod(0o700); "
            f"pathlib.Path({str(runtime / 'empty.toml')!r}).touch(mode=0o600)"
        )
        await self.checked_exec(environment, "python3 -c " + shlex.quote(verify), timeout_sec=10)
        verify_bundle = (
            "import hashlib,json,pathlib\n"
            f"root=pathlib.Path({self.runtime_dir!r})\n"
            f"pins={{'sting-auth':{self.options.helper_sha256!r},"
            f"'sting-auth.provenance.json':{self.options.helper_provenance_sha256!r},"
            f"{native_name!r}:{native_digest!r}}}\n"
            "for name,digest in pins.items():\n"
            "    with (root/name).open('rb') as stream:\n"
            "        observed=hashlib.file_digest(stream,'sha256').hexdigest()\n"
            "    if observed!=digest:\n"
            "        raise ValueError('uploaded helper bundle digest mismatch: '+name)\n"
            "metadata=json.loads((root/'sting-auth.provenance.json').read_text())\n"
            f"assert metadata['executable_sha256']=={self.options.helper_sha256!r}\n"
            f"assert metadata['schema']==2 and metadata['native']['filename']=={native_name!r}\n"
            f"assert metadata['native']['shipped_sha256']=={native_digest!r} and metadata['native']['bytes']=={native_bytes}\n"
            "(root/'sting-auth').chmod(0o700)\n"
            "(root/'sting-auth.provenance.json').chmod(0o600)\n"
            f"(root/{native_name!r}).chmod(0o600)\n"
        )
        await self.checked_exec(environment, "python3 -c " + shlex.quote(verify_bundle), timeout_sec=10)
        if not self.options.allow_paid:
            health = self.options.provider_base_url.rstrip("/") + "/health"
            probe = (
                "import json,urllib.request; "
                f"r=json.load(urllib.request.urlopen({health!r},timeout=5)); "
                "assert r=={'fixture':'sting-heldout-v1','paid':False},'not the unpaid Sting fixture'"
            )
            await self.checked_exec(environment, "python3 -c " + shlex.quote(probe), timeout_sec=10)

    async def sync_logs(self, environment):
        with tempfile.TemporaryDirectory(prefix="sting-harbor-logs-") as temporary:
            await environment.download_dir(str(PurePosixPath(self.runtime_dir) / "trajectory"), temporary)
            shutil.copytree(temporary, self.logs_dir, dirs_exist_ok=True)
        for path in self.logs_dir.rglob("*"):
            if not path.is_symlink():
                path.chmod(0o700 if path.is_dir() else 0o600)

    async def run(self, instruction: str, environment: BaseEnvironment, context: AgentContext) -> None:
        if self.runtime_dir is None:
            raise RuntimeError("setup must complete before run")
        runtime = PurePosixPath(self.runtime_dir)
        credential = "ANTHROPIC_API_KEY" if self.provider == "anthropic" else "OPENAI_API_KEY"
        if self.options.allow_paid:
            api_key = self.extra_env.get(credential)
            if not api_key:
                raise ValueError(f"Paid execution requires explicit --ae {credential}=...; host credentials are never inherited")
        else:
            if self.provider != "anthropic":
                raise ValueError("The unpaid fixture implements Anthropic's protocol only")
            api_key = "sting-unpaid-fixture"
        argv = [str(runtime / "sting"), "--config", str(runtime / "empty.toml")]
        pins = {
            "agent.max_tokens": self.options.max_tokens,
            "agent.bash_timeout": self.options.bash_timeout_sec,
            "judge.max_failures": self.options.judge_max_failures,
            "judge.model": self.model_name,
            f"providers.{self.provider}.base_url": self.options.provider_base_url,
        }
        for key, value in pins.items():
            argv.extend(["--set", f"{key}={value}"])
        argv.extend([
            "ask", "--model", self.model_name, "--dir", self.options.project_dir,
            "--no-sandbox", "--trajectory", str(runtime / "trajectory"), instruction,
        ])
        config = {
            "argv": argv, "model": self.model_name,
            "binary_sha256": self.options.binary_sha256,
            "helper_sha256": self.options.helper_sha256,
            "helper_provenance_sha256": self.options.helper_provenance_sha256,
            "native_addon": self.native_package,
            "credential_mode": "explicit_native_api_key",
            "provider_scope": ["anthropic", "openai"],
            "project_dir": self.options.project_dir,
            "logs_dir": str(runtime / "trajectory"),
            "home": self.canonical_env["HOME"], "tmpdir": self.canonical_env["TMPDIR"],
            "canonical_env": self.canonical_env,
            "credential_env": credential, "provider_base_url": self.options.provider_base_url,
            "allow_paid": self.options.allow_paid,
            "agent_max_tokens_per_call": self.options.max_tokens,
            "judge_verifier_token_caps": "Native pinned-binary policy; not overridden",
            "wall_time_sec": self.options.wall_time_sec,
            "cancel_grace_sec": self.options.cancel_grace_sec,
            "judge_enabled": True, "spec_checks_enabled": True,
        }
        with tempfile.TemporaryDirectory(prefix="sting-harbor-launch-") as temporary:
            launch = Path(temporary) / "launch.json"
            launch.write_text(json.dumps(config, ensure_ascii=False) + "\n", encoding="utf-8")
            launch.chmod(0o600)
            await environment.upload_file(launch, str(runtime / "launch.json"))
        context.metadata = {"pins": config, "filesystem_retained": True, "accounting_complete": False}
        command = shlex.join(["python3", str(runtime / "supervisor.py"), str(runtime / "launch.json")])
        execution = asyncio.create_task(environment.exec(
            command=command,
            env={"STING_HARBOR_API_KEY": api_key},
            timeout_sec=self.options.wall_time_sec + self.options.cancel_grace_sec + 30,
        ))
        cancelled = False
        try:
            result = await asyncio.shield(execution)
            if result.return_code:
                raise RuntimeError(f"Sting supervisor exited {result.return_code}: {result.stderr}")
        except asyncio.CancelledError:
            cancelled = True
            cancel = shlex.join([
                "python3", str(runtime / "supervisor.py"), "cancel",
                str(runtime / "trajectory" / "run.json"),
            ])
            await self.checked_exec(environment, cancel, timeout_sec=10)
            await asyncio.wait_for(asyncio.shield(execution), self.options.cancel_grace_sec + 20)
        finally:
            try:
                await self.sync_logs(environment)
                state_path = self.logs_dir / "run.json"
                if state_path.is_file():
                    context.metadata["execution"] = json.loads(state_path.read_text())
                trace = self.logs_dir / "trajectory.json"
                if trace.is_file():
                    validator = TrajectoryValidator()
                    if not validator.validate(str(trace)):
                        raise RuntimeError("Invalid native ATIF: " + "; ".join(validator.get_errors()))
                    document = json.loads(trace.read_text())
                    context.metadata["trajectory_notes"] = document.get("notes")
                    context.metadata["trajectory_omissions"] = document.get("extra", {}).get("omissions")
                    # These are reported native totals, not proof of complete provider billing.
                    metrics = document.get("final_metrics") or {}
                    context.n_input_tokens = metrics.get("total_prompt_tokens")
                    context.n_cache_tokens = metrics.get("total_cached_tokens")
                    context.n_output_tokens = metrics.get("total_completion_tokens")
                else:
                    context.metadata["trajectory_missing"] = True
            except Exception as exc:
                context.metadata["collection_error"] = f"{type(exc).__name__}: {exc}"
                if not cancelled:
                    raise
        if cancelled:
            raise asyncio.CancelledError
        state = context.metadata.get("execution", {})
        if state.get("status") != "exited" or state.get("return_code") != 0:
            raise RuntimeError(f"Sting execution did not succeed: {state.get('status')}, exit {state.get('return_code')}; state and filesystem retained")
        if context.metadata.get("trajectory_missing"):
            raise RuntimeError("Sting exited without trajectory.json; state and filesystem retained")
